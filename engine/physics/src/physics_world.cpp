#include "moonlite/physics/physics_world.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>

#if MOONLITE_ENABLE_JOLT
#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#endif

namespace moonlite::physics {

#if MOONLITE_ENABLE_JOLT

namespace {

namespace Layers {
static constexpr JPH::ObjectLayer NON_MOVING = 0;
static constexpr JPH::ObjectLayer MOVING = 1;
static constexpr JPH::ObjectLayer NUM_LAYERS = 2;
} // namespace Layers

namespace BroadPhaseLayers {
static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
static constexpr JPH::BroadPhaseLayer MOVING(1);
static constexpr uint32_t NUM_LAYERS = 2;
} // namespace BroadPhaseLayers

class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override {
        switch (inObject1) {
        case Layers::NON_MOVING:
            return inObject2 == Layers::MOVING;
        case Layers::MOVING:
            return true;
        default:
            return false;
        }
    }
};

class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
public:
    BPLayerInterfaceImpl() {
        object_to_bp_[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
        object_to_bp_[Layers::MOVING] = BroadPhaseLayers::MOVING;
    }
    JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override {
        return object_to_bp_[inLayer];
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override {
        switch (static_cast<JPH::BroadPhaseLayer::Type>(inLayer)) {
        case 0: return "NON_MOVING";
        case 1: return "MOVING";
        default: return "INVALID";
        }
    }
#endif

private:
    JPH::BroadPhaseLayer object_to_bp_[Layers::NUM_LAYERS];
};

class ObjectVsBroadPhaseLayerFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override {
        switch (inLayer1) {
        case Layers::NON_MOVING:
            return inLayer2 == BroadPhaseLayers::MOVING;
        case Layers::MOVING:
            return true;
        default:
            return false;
        }
    }
};

// Bridge Jolt JobSystem to MoonLite JobSystem worker pool
class MoonLiteJoltJobSystem final : public JPH::JobSystemWithBarrier {
public:
    explicit MoonLiteJoltJobSystem(moonlite::JobSystem* engine_jobs) noexcept
        : JPH::JobSystemWithBarrier(1024), engine_jobs_(engine_jobs) {
        for (uint32_t i = 0; i < kMaxJobs; ++i) {
            free_indices_.push_back(kMaxJobs - 1 - i);
        }
    }

    ~MoonLiteJoltJobSystem() override {
        while (active_jobs_.load(std::memory_order_acquire) > 0) {
            std::this_thread::yield();
        }
    }

    int GetMaxConcurrency() const override {
        if (!engine_jobs_ || engine_jobs_->is_single_threaded()) return 1;
        return static_cast<int>(std::max<uint32_t>(1, engine_jobs_->worker_count() + 1));
    }

    JobHandle CreateJob(const char* /*inName*/, JPH::ColorArg /*inColor*/, const JobFunction& inJobFunction,
                        JPH::uint32 inNumDependencies = 0) override {
        uint32_t idx = UINT32_MAX;
        {
            std::lock_guard lock(pool_mutex_);
            if (!free_indices_.empty()) {
                idx = free_indices_.back();
                free_indices_.pop_back();
            }
        }
        if (idx == UINT32_MAX) {
            JobHandle h;
            return h;
        }
        Job* job = new (&jobs_[idx]) Job("MLJob", JPH::Color::sWhite, this, inJobFunction, inNumDependencies);
        JobHandle handle(job);
        if (inNumDependencies == 0) {
            QueueJob(job);
        }
        return handle;
    }

protected:
    void QueueJob(Job* inJob) override {
        inJob->AddRef();
        if (engine_jobs_ && !engine_jobs_->is_single_threaded()) {
            active_jobs_.fetch_add(1, std::memory_order_acq_rel);
            engine_jobs_->dispatch([this, inJob]() {
                inJob->Execute();
                inJob->Release();
                active_jobs_.fetch_sub(1, std::memory_order_release);
            });
        } else {
            inJob->Execute();
            inJob->Release();
        }
    }

    void QueueJobs(Job** inJobs, JPH::uint inNumJobs) override {
        for (JPH::uint i = 0; i < inNumJobs; ++i) {
            QueueJob(inJobs[i]);
        }
    }

    void FreeJob(Job* inJob) override {
        const ptrdiff_t idx = inJob - reinterpret_cast<Job*>(jobs_);
        inJob->~Job();
        std::lock_guard lock(pool_mutex_);
        free_indices_.push_back(static_cast<uint32_t>(idx));
    }

private:
    static constexpr uint32_t kMaxJobs = 1024;
    moonlite::JobSystem* engine_jobs_{nullptr};
    std::atomic<uint32_t> active_jobs_{0};
    std::mutex pool_mutex_;
    alignas(Job) std::byte jobs_[kMaxJobs][sizeof(Job)]{};
    std::vector<uint32_t> free_indices_;
};

std::mutex g_jolt_init_mutex;
uint32_t g_jolt_ref_count = 0;

void retain_jolt_globals() noexcept {
    std::lock_guard lock(g_jolt_init_mutex);
    if (g_jolt_ref_count++ == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }
}

void release_jolt_globals() noexcept {
    std::lock_guard lock(g_jolt_init_mutex);
    if (g_jolt_ref_count > 0 && --g_jolt_ref_count == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

inline JPH::RVec3 to_jph(const Vec3& v) noexcept { return JPH::RVec3(v.x, v.y, v.z); }
inline JPH::Vec3 to_jph3(const Vec3& v) noexcept { return JPH::Vec3(v.x, v.y, v.z); }
inline JPH::Quat to_jph(const Quat& q) noexcept {
    const Quat n = q.normalized();
    return JPH::Quat(n.x, n.y, n.z, n.w);
}
inline Vec3 from_jph(JPH::RVec3Arg v) noexcept {
    return Vec3{static_cast<float>(v.GetX()), static_cast<float>(v.GetY()), static_cast<float>(v.GetZ())};
}
inline Quat from_jph(JPH::QuatArg q) noexcept {
    return Quat{q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
}

JPH::ShapeRefC make_jph_shape(const BodyDesc& desc) noexcept {
    switch (desc.shape) {
    case ShapeType::Sphere:
        return new JPH::SphereShape(std::max(0.05f, desc.half_extents.x));
    case ShapeType::Capsule:
        return new JPH::CapsuleShape(std::max(0.05f, desc.half_extents.y),
                                     std::max(0.05f, desc.half_extents.x));
    case ShapeType::Mesh:
        if (desc.mesh_vertices.size() >= 3 && desc.mesh_indices.size() >= 3) {
            JPH::VertexList verts;
            verts.reserve(desc.mesh_vertices.size());
            for (const Vec3& v : desc.mesh_vertices) {
                verts.push_back(JPH::Float3(v.x, v.y, v.z));
            }
            JPH::IndexedTriangleList tris;
            const size_t tri_count = desc.mesh_indices.size() / 3;
            tris.reserve(tri_count);
            for (size_t i = 0; i < tri_count; ++i) {
                const uint32_t i0 = desc.mesh_indices[i * 3 + 0];
                const uint32_t i1 = desc.mesh_indices[i * 3 + 1];
                const uint32_t i2 = desc.mesh_indices[i * 3 + 2];
                if (i0 < verts.size() && i1 < verts.size() && i2 < verts.size()) {
                    tris.push_back(JPH::IndexedTriangle(i0, i1, i2));
                }
            }
            if (!tris.empty()) {
                JPH::MeshShapeSettings settings(verts, tris);
                auto res = settings.Create();
                if (res.IsValid()) return res.Get();
            }
        }
        return new JPH::BoxShape(JPH::Vec3(
            std::max(0.05f, desc.half_extents.x),
            std::max(0.05f, desc.half_extents.y),
            std::max(0.05f, desc.half_extents.z)));
    case ShapeType::ConvexHull:
        if (desc.mesh_vertices.size() >= 4) {
            JPH::Array<JPH::Vec3> pts;
            pts.reserve(desc.mesh_vertices.size());
            for (const Vec3& v : desc.mesh_vertices) {
                pts.push_back(JPH::Vec3(v.x, v.y, v.z));
            }
            JPH::ConvexHullShapeSettings settings(pts);
            auto res = settings.Create();
            if (res.IsValid()) return res.Get();
        }
        return new JPH::BoxShape(JPH::Vec3(
            std::max(0.05f, desc.half_extents.x),
            std::max(0.05f, desc.half_extents.y),
            std::max(0.05f, desc.half_extents.z)));
    case ShapeType::Box:
    default:
        return new JPH::BoxShape(JPH::Vec3(
            std::max(0.05f, desc.half_extents.x),
            std::max(0.05f, desc.half_extents.y),
            std::max(0.05f, desc.half_extents.z)));
    }
}

class MoonLiteContactListener final : public JPH::ContactListener {
public:
    void register_body(JPH::BodyID jph_id, uint32_t slot, EntityId entity) noexcept {
        std::lock_guard lock(mutex_);
        id_map_[jph_id.GetIndexAndSequenceNumber()] = {slot, entity};
    }

    void unregister_body(JPH::BodyID jph_id) noexcept {
        std::lock_guard lock(mutex_);
        id_map_.erase(jph_id.GetIndexAndSequenceNumber());
    }

    void OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
                        const JPH::ContactManifold& inManifold,
                        JPH::ContactSettings& /*ioSettings*/) override {
        push_manifold_event(inBody1, inBody2, inManifold, CollisionEventType::Enter);
    }

    void OnContactPersisted(const JPH::Body& inBody1, const JPH::Body& inBody2,
                            const JPH::ContactManifold& inManifold,
                            JPH::ContactSettings& /*ioSettings*/) override {
        push_manifold_event(inBody1, inBody2, inManifold, CollisionEventType::Stay);
    }

    void OnContactRemoved(const JPH::SubShapeIDPair& inSubShapePair) override {
        std::lock_guard lock(mutex_);
        CollisionEvent ev{};
        ev.type = CollisionEventType::Exit;
        if (auto it1 = id_map_.find(inSubShapePair.GetBody1ID().GetIndexAndSequenceNumber()); it1 != id_map_.end()) {
            ev.body_a = it1->second.first;
            ev.entity_a = it1->second.second;
        }
        if (auto it2 = id_map_.find(inSubShapePair.GetBody2ID().GetIndexAndSequenceNumber()); it2 != id_map_.end()) {
            ev.body_b = it2->second.first;
            ev.entity_b = it2->second.second;
        }
        events_.push_back(ev);
    }

    std::vector<CollisionEvent> drain() noexcept {
        std::lock_guard lock(mutex_);
        std::vector<CollisionEvent> out;
        out.swap(events_);
        return out;
    }

    void clear() noexcept {
        std::lock_guard lock(mutex_);
        events_.clear();
        id_map_.clear();
    }

private:
    void push_manifold_event(const JPH::Body& b1, const JPH::Body& b2,
                             const JPH::ContactManifold& manifold,
                             CollisionEventType type) noexcept {
        CollisionEvent ev{};
        ev.type = type;
        const uint64_t ud1 = b1.GetUserData();
        const uint64_t ud2 = b2.GetUserData();
        ev.body_a = static_cast<uint32_t>(ud1 >> 32);
        ev.entity_a = EntityId::from_bits(static_cast<uint32_t>(ud1 & 0xFFFFFFFFu));
        ev.body_b = static_cast<uint32_t>(ud2 >> 32);
        ev.entity_b = EntityId::from_bits(static_cast<uint32_t>(ud2 & 0xFFFFFFFFu));
        ev.is_sensor = b1.IsSensor() || b2.IsSensor();
        const JPH::RVec3 pt = !manifold.mRelativeContactPointsOn1.empty()
                                  ? manifold.GetWorldSpaceContactPointOn1(0)
                                  : manifold.mBaseOffset;
        ev.point = from_jph(pt);
        ev.normal = {manifold.mWorldSpaceNormal.GetX(), manifold.mWorldSpaceNormal.GetY(),
                     manifold.mWorldSpaceNormal.GetZ()};
        ev.impulse = std::max(0.0f, manifold.mPenetrationDepth);
        std::lock_guard lock(mutex_);
        events_.push_back(ev);
    }

    std::mutex mutex_;
    std::vector<CollisionEvent> events_;
    std::unordered_map<uint32_t, std::pair<uint32_t, EntityId>> id_map_;
};

} // namespace

struct JoltGlobalsGuard {
    JoltGlobalsGuard() noexcept { retain_jolt_globals(); }
    ~JoltGlobalsGuard() noexcept { release_jolt_globals(); }
};

struct PhysicsWorld::Impl {
    struct BodyRecord {
        JPH::BodyID jph_id{};
        EntityId entity{EntityId::null()};
        bool alive{false};
    };

    JoltGlobalsGuard jolt_globals;
    JPH::TempAllocatorImplWithMallocFallback temp_alloc{16 * 1024 * 1024};
    std::unique_ptr<MoonLiteJoltJobSystem> jolt_jobs;
    BPLayerInterfaceImpl bp_layer_interface;
    ObjectVsBroadPhaseLayerFilterImpl obj_vs_bp_filter;
    ObjectLayerPairFilterImpl obj_pair_filter;
    MoonLiteContactListener contact_listener;
    JPH::PhysicsSystem system;
    std::vector<BodyRecord> bodies{BodyRecord{}};
    bool initialized{false};

    explicit Impl(JobSystem* external_jobs) noexcept {
        jolt_jobs = std::make_unique<MoonLiteJoltJobSystem>(external_jobs);
        constexpr uint32_t kMaxBodies = 4096;
        constexpr uint32_t kNumBodyMutexes = 0;
        constexpr uint32_t kMaxBodyPairs = 4096;
        constexpr uint32_t kMaxContactConstraints = 2048;
        system.Init(kMaxBodies, kNumBodyMutexes, kMaxBodyPairs, kMaxContactConstraints,
                    bp_layer_interface, obj_vs_bp_filter, obj_pair_filter);
        system.SetContactListener(&contact_listener);
        system.SetGravity(JPH::Vec3(0.0f, -9.81f, 0.0f));
        initialized = true;
    }

    ~Impl() noexcept {
        if (initialized) {
            system.SetContactListener(nullptr);
            JPH::BodyInterface& bi = system.GetBodyInterfaceNoLock();
            for (size_t i = 1; i < bodies.size(); ++i) {
                if (bodies[i].alive) {
                    bi.RemoveBody(bodies[i].jph_id);
                    bi.DestroyBody(bodies[i].jph_id);
                }
            }
            jolt_jobs.reset();
        }
    }

    uint32_t find_slot_by_jph_id(JPH::BodyID id) const noexcept {
        for (uint32_t i = 1; i < bodies.size(); ++i) {
            if (bodies[i].alive && bodies[i].jph_id == id) return i;
        }
        return 0;
    }
};

void CharacterVirtual::update(float dt, const Vec3& desired_velocity, float gravity, float floor_y) noexcept {
    velocity.x = desired_velocity.x;
    velocity.z = desired_velocity.z;
    if (grounded && desired_velocity.y > 0.0f) {
        velocity.y = desired_velocity.y;
        grounded = false;
    }
    velocity.y += gravity * dt;
    position += velocity * dt;

    const float min_center_y = floor_y + half_height;
    if (position.y <= min_center_y) {
        position.y = min_center_y;
        velocity.y = 0.0f;
        grounded = true;
    }
}

void CharacterVirtual::update_in_world(PhysicsWorld& world, float dt, const Vec3& desired_velocity, float gravity) noexcept {
    JPH::CharacterVirtualSettings settings;
    settings.mShape = new JPH::CapsuleShape(std::max(0.1f, half_height - radius), std::max(0.05f, radius));
    settings.mMaxSlopeAngle = JPH::DegreesToRadians(45.0f);

    JPH::CharacterVirtual jph_char(&settings, to_jph(position), JPH::Quat::sIdentity(), 0, &world.impl()->system);
    Vec3 vel = desired_velocity;
    vel.y += gravity * dt;
    jph_char.SetLinearVelocity(to_jph3(vel));

    JPH::CharacterVirtual::ExtendedUpdateSettings ext;
    jph_char.ExtendedUpdate(
        dt,
        JPH::Vec3(0.0f, gravity, 0.0f),
        ext,
        world.impl()->system.GetDefaultBroadPhaseLayerFilter(Layers::MOVING),
        world.impl()->system.GetDefaultLayerFilter(Layers::MOVING),
        {},
        {},
        world.impl()->temp_alloc);

    position = from_jph(jph_char.GetPosition());
    const JPH::Vec3 new_v = jph_char.GetLinearVelocity();
    velocity = {new_v.GetX(), new_v.GetY(), new_v.GetZ()};
    grounded = jph_char.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
}

PhysicsWorld::PhysicsWorld(JobSystem* external_jobs) noexcept
    : impl_(std::make_unique<Impl>(external_jobs)) {}

PhysicsWorld::~PhysicsWorld() noexcept = default;

uint32_t PhysicsWorld::create_body(const BodyDesc& desc) noexcept {
    JPH::EMotionType jph_motion = JPH::EMotionType::Dynamic;
    JPH::ObjectLayer layer = Layers::MOVING;
    if (desc.motion == MotionType::Static) {
        jph_motion = JPH::EMotionType::Static;
        layer = Layers::NON_MOVING;
    } else if (desc.motion == MotionType::Kinematic) {
        jph_motion = JPH::EMotionType::Kinematic;
    }

    const uint32_t slot = static_cast<uint32_t>(impl_->bodies.size());
    JPH::BodyCreationSettings bcs(
        make_jph_shape(desc),
        to_jph(desc.position),
        to_jph(desc.rotation),
        jph_motion,
        layer);
    bcs.mRestitution = desc.restitution;
    bcs.mIsSensor = desc.is_sensor;
    if (desc.is_sensor) {
        bcs.mCollideKinematicVsNonDynamic = true;
    }
    bcs.mUserData = (static_cast<uint64_t>(slot) << 32) | static_cast<uint64_t>(desc.entity.to_bits());
    if (desc.motion == MotionType::Dynamic && desc.mass > 0.0f) {
        bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        bcs.mMassPropertiesOverride.mMass = desc.mass;
    }

    JPH::BodyInterface& bi = impl_->system.GetBodyInterface();
    JPH::BodyID jph_id = bi.CreateAndAddBody(bcs, desc.motion == MotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    if (jph_id.IsInvalid()) return 0;

    impl_->bodies.push_back(Impl::BodyRecord{jph_id, desc.entity, true});
    impl_->contact_listener.register_body(jph_id, slot, desc.entity);
    return slot;
}

void PhysicsWorld::destroy_body(uint32_t body_id) noexcept {
    if (body_id == 0 || body_id >= impl_->bodies.size()) return;
    auto& rec = impl_->bodies[body_id];
    if (!rec.alive) return;
    impl_->contact_listener.unregister_body(rec.jph_id);
    JPH::BodyInterface& bi = impl_->system.GetBodyInterface();
    bi.RemoveBody(rec.jph_id);
    bi.DestroyBody(rec.jph_id);
    rec.alive = false;
}

void PhysicsWorld::clear() noexcept {
    if (!impl_) return;
    JPH::BodyInterface& bi = impl_->system.GetBodyInterface();
    for (size_t i = 1; i < impl_->bodies.size(); ++i) {
        auto& rec = impl_->bodies[i];
        if (!rec.alive) continue;
        impl_->contact_listener.unregister_body(rec.jph_id);
        bi.RemoveBody(rec.jph_id);
        bi.DestroyBody(rec.jph_id);
        rec.alive = false;
    }
    impl_->contact_listener.clear();
    impl_->bodies.clear();
    impl_->bodies.push_back(Impl::BodyRecord{}); // slot 0 is reserved as invalid handle
}

void PhysicsWorld::set_linear_velocity(uint32_t body_id, const Vec3& v) noexcept {
    if (body_id == 0 || body_id >= impl_->bodies.size() || !impl_->bodies[body_id].alive) return;
    impl_->system.GetBodyInterface().SetLinearVelocity(impl_->bodies[body_id].jph_id, to_jph3(v));
}

void PhysicsWorld::set_angular_velocity(uint32_t body_id, const Vec3& w) noexcept {
    if (body_id == 0 || body_id >= impl_->bodies.size() || !impl_->bodies[body_id].alive) return;
    impl_->system.GetBodyInterface().SetAngularVelocity(impl_->bodies[body_id].jph_id, to_jph3(w));
}

void PhysicsWorld::add_force(uint32_t body_id, const Vec3& force) noexcept {
    if (body_id == 0 || body_id >= impl_->bodies.size() || !impl_->bodies[body_id].alive) return;
    impl_->system.GetBodyInterface().AddForce(impl_->bodies[body_id].jph_id, to_jph3(force));
}

void PhysicsWorld::add_impulse(uint32_t body_id, const Vec3& impulse) noexcept {
    if (body_id == 0 || body_id >= impl_->bodies.size() || !impl_->bodies[body_id].alive) return;
    impl_->system.GetBodyInterface().AddImpulse(impl_->bodies[body_id].jph_id, to_jph3(impulse));
}

Vec3 PhysicsWorld::get_position(uint32_t body_id) const noexcept {
    if (body_id == 0 || body_id >= impl_->bodies.size() || !impl_->bodies[body_id].alive) return {};
    return from_jph(impl_->system.GetBodyInterface().GetPosition(impl_->bodies[body_id].jph_id));
}

Vec3 PhysicsWorld::get_linear_velocity(uint32_t body_id) const noexcept {
    if (body_id == 0 || body_id >= impl_->bodies.size() || !impl_->bodies[body_id].alive) return {};
    const JPH::Vec3 v = impl_->system.GetBodyInterface().GetLinearVelocity(impl_->bodies[body_id].jph_id);
    return Vec3{v.GetX(), v.GetY(), v.GetZ()};
}

void PhysicsWorld::step(float dt, JobSystem* /*jobs*/) noexcept {
    if (dt <= 0.0f) return;
    const int collision_steps = 1;
    impl_->system.Update(dt, collision_steps, &impl_->temp_alloc, impl_->jolt_jobs.get());
}

void PhysicsWorld::sync_to_ecs(EcsWorld& world) noexcept {
    const JPH::BodyInterface& bi = impl_->system.GetBodyInterface();
    for (size_t i = 1; i < impl_->bodies.size(); ++i) {
        const auto& b = impl_->bodies[i];
        if (!b.alive || b.entity.is_null()) continue;
        if (Transform* t = world.try_get_mut<Transform>(b.entity)) {
            JPH::RVec3 pos;
            JPH::Quat rot;
            bi.GetPositionAndRotation(b.jph_id, pos, rot);
            t->position = from_jph(pos);
            t->rotation = from_jph(rot);
            t->dirty = 1;
        }
    }
}

std::vector<CollisionEvent> PhysicsWorld::drain_collision_events() noexcept {
    return impl_->contact_listener.drain();
}

void PhysicsWorld::raycast_batch(std::span<const RayQuery> queries, std::span<RaycastHit> out_hits, JobSystem* jobs) const noexcept {
    const uint32_t count = static_cast<uint32_t>(std::min(queries.size(), out_hits.size()));
    const JPH::NarrowPhaseQuery& np = impl_->system.GetNarrowPhaseQuery();

    auto worker = [&](uint32_t begin, uint32_t end) {
        for (uint32_t q = begin; q < end; ++q) {
            RaycastHit res{};
            res.distance = queries[q].max_distance;
            const Vec3 dir = queries[q].ray.direction.normalized();
            const JPH::RRayCast ray(to_jph(queries[q].ray.origin), to_jph3(dir * queries[q].max_distance));
            JPH::RayCastResult hit;
            if (np.CastRay(ray, hit)) {
                res.hit = true;
                res.distance = hit.mFraction * queries[q].max_distance;
                res.point = queries[q].ray.origin + dir * res.distance;
                res.body_id = impl_->find_slot_by_jph_id(hit.mBodyID);
                if (res.body_id != 0) {
                    res.entity = impl_->bodies[res.body_id].entity;
                }
                JPH::BodyLockRead lock(impl_->system.GetBodyLockInterface(), hit.mBodyID);
                if (lock.Succeeded()) {
                    const JPH::Vec3 n = lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, ray.GetPointOnRay(hit.mFraction));
                    res.normal = {n.GetX(), n.GetY(), n.GetZ()};
                }
            }
            out_hits[q] = res;
        }
    };

    if (jobs && count >= 16) {
        jobs->parallel_for(count, 16, worker);
    } else {
        worker(0, count);
    }
}

uint32_t PhysicsWorld::overlap_sphere(const OverlapQuery& query, std::span<uint32_t> out_body_ids) const noexcept {
    const JPH::ShapeRefC sphere = new JPH::SphereShape(std::max(0.05f, query.radius));
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    const JPH::RMat44 xform = JPH::RMat44::sTranslation(to_jph(query.center));
    impl_->system.GetNarrowPhaseQuery().CollideShape(
        sphere, JPH::Vec3::sReplicate(1.0f), xform, JPH::CollideShapeSettings(), to_jph(query.center), collector);

    uint32_t found = 0;
    for (const JPH::CollideShapeResult& r : collector.mHits) {
        const uint32_t slot = impl_->find_slot_by_jph_id(r.mBodyID2);
        if (slot != 0) {
            if (found < out_body_ids.size()) {
                out_body_ids[found] = slot;
            }
            ++found;
        }
    }
    return found;
}

void PhysicsWorld::sweep_batch(std::span<const SweepQuery> queries, std::span<RaycastHit> out_hits) const noexcept {
    const size_t count = std::min(queries.size(), out_hits.size());
    const JPH::NarrowPhaseQuery& np = impl_->system.GetNarrowPhaseQuery();

    for (size_t q = 0; q < count; ++q) {
        RaycastHit res{};
        res.distance = queries[q].max_distance;
        const JPH::ShapeRefC sphere = new JPH::SphereShape(std::max(0.05f, queries[q].radius));
        const Vec3 dir = queries[q].direction.normalized();
        const JPH::RShapeCast shape_cast(
            sphere,
            JPH::Vec3::sReplicate(1.0f),
            JPH::RMat44::sTranslation(to_jph(queries[q].origin)),
            to_jph3(dir * queries[q].max_distance));

        JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
        np.CastShape(shape_cast, JPH::ShapeCastSettings(), to_jph(queries[q].origin), collector);
        if (collector.HadHit()) {
            res.hit = true;
            res.distance = collector.mHit.mFraction * queries[q].max_distance;
            res.point = queries[q].origin + dir * res.distance;
            res.body_id = impl_->find_slot_by_jph_id(collector.mHit.mBodyID2);
            if (res.body_id != 0) {
                res.entity = impl_->bodies[res.body_id].entity;
            }
            const JPH::Vec3 n = -collector.mHit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY());
            res.normal = {n.GetX(), n.GetY(), n.GetZ()};
        }
        out_hits[q] = res;
    }
}

void PhysicsWorld::set_gravity(const Vec3& g) noexcept {
    impl_->system.SetGravity(to_jph3(g));
}

size_t PhysicsWorld::body_count() const noexcept {
    size_t n = 0;
    for (size_t i = 1; i < impl_->bodies.size(); ++i) {
        if (impl_->bodies[i].alive) ++n;
    }
    return n;
}

bool PhysicsWorld::using_jolt() const noexcept {
    return true;
}

#else
// Non-Jolt fallback if explicitly disabled via -DMOONLITE_ENABLE_JOLT=OFF
struct PhysicsWorld::Impl {
    Vec3 gravity{0.0f, -9.81f, 0.0f};
};
PhysicsWorld::PhysicsWorld(JobSystem*) noexcept : impl_(std::make_unique<Impl>()) {}
PhysicsWorld::~PhysicsWorld() noexcept = default;
uint32_t PhysicsWorld::create_body(const BodyDesc&) noexcept { return 0; }
void PhysicsWorld::destroy_body(uint32_t) noexcept {}
void PhysicsWorld::clear() noexcept {}
void PhysicsWorld::set_linear_velocity(uint32_t, const Vec3&) noexcept {}
void PhysicsWorld::set_angular_velocity(uint32_t, const Vec3&) noexcept {}
void PhysicsWorld::add_force(uint32_t, const Vec3&) noexcept {}
void PhysicsWorld::add_impulse(uint32_t, const Vec3&) noexcept {}
Vec3 PhysicsWorld::get_position(uint32_t) const noexcept { return {}; }
Vec3 PhysicsWorld::get_linear_velocity(uint32_t) const noexcept { return {}; }
void PhysicsWorld::step(float, JobSystem*) noexcept {}
void PhysicsWorld::sync_to_ecs(EcsWorld&) noexcept {}
std::vector<CollisionEvent> PhysicsWorld::drain_collision_events() noexcept { return {}; }
void PhysicsWorld::raycast_batch(std::span<const RayQuery>, std::span<RaycastHit>, JobSystem*) const noexcept {}
uint32_t PhysicsWorld::overlap_sphere(const OverlapQuery&, std::span<uint32_t>) const noexcept { return 0; }
void PhysicsWorld::sweep_batch(std::span<const SweepQuery>, std::span<RaycastHit>) const noexcept {}
void PhysicsWorld::set_gravity(const Vec3& g) noexcept { impl_->gravity = g; }
size_t PhysicsWorld::body_count() const noexcept { return 0; }
bool PhysicsWorld::using_jolt() const noexcept { return false; }
void CharacterVirtual::update(float, const Vec3&, float, float) noexcept {}
void CharacterVirtual::update_in_world(PhysicsWorld&, float, const Vec3&, float) noexcept {}
#endif

} // namespace moonlite::physics
