#include "moonlite/physics/physics_world.hpp"

#include <algorithm>
#include <cmath>

namespace moonlite::physics {

namespace {
Aabb body_aabb(const BodyDesc& d) noexcept {
    const float r = (d.shape == ShapeType::Sphere)
                        ? d.half_extents.x
                        : std::max({d.half_extents.x, d.half_extents.y, d.half_extents.z});
    const Vec3 ext = (d.shape == ShapeType::Box) ? d.half_extents : Vec3{r, r, r};
    return Aabb{d.position - ext, d.position + ext};
}

bool intersect_ray_aabb(const Ray& ray, const Aabb& box, float max_dist, float& t_out, Vec3& n_out) noexcept {
    float tmin = 0.0f;
    float tmax = max_dist;
    Vec3 hit_n{0.0f, 1.0f, 0.0f};

    const float orig[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const float dir[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
    const float bmin[3] = {box.min.x, box.min.y, box.min.z};
    const float bmax[3] = {box.max.x, box.max.y, box.max.z};

    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(dir[axis]) < 1e-7f) {
            if (orig[axis] < bmin[axis] || orig[axis] > bmax[axis]) return false;
        } else {
            const float inv = 1.0f / dir[axis];
            float t1 = (bmin[axis] - orig[axis]) * inv;
            float t2 = (bmax[axis] - orig[axis]) * inv;
            float sign = -1.0f;
            if (t1 > t2) {
                std::swap(t1, t2);
                sign = 1.0f;
            }
            if (t1 > tmin) {
                tmin = t1;
                hit_n = {axis == 0 ? sign : 0.0f, axis == 1 ? sign : 0.0f, axis == 2 ? sign : 0.0f};
            }
            tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    t_out = tmin;
    n_out = hit_n;
    return true;
}
} // namespace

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

uint32_t PhysicsWorld::create_body(const BodyDesc& desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(bodies_.size());
    bodies_.push_back(Body{desc, {0.0f, 0.0f, 0.0f}, true});
    return id;
}

void PhysicsWorld::destroy_body(uint32_t body_id) noexcept {
    if (body_id != 0 && body_id < bodies_.size()) {
        bodies_[body_id].alive = false;
    }
}

void PhysicsWorld::set_linear_velocity(uint32_t body_id, const Vec3& v) noexcept {
    if (body_id != 0 && body_id < bodies_.size() && bodies_[body_id].alive) {
        bodies_[body_id].linear_vel = v;
    }
}

Vec3 PhysicsWorld::get_position(uint32_t body_id) const noexcept {
    if (body_id != 0 && body_id < bodies_.size() && bodies_[body_id].alive) {
        return bodies_[body_id].desc.position;
    }
    return {};
}

void PhysicsWorld::step(float dt, JobSystem* jobs) noexcept {
    const uint32_t count = static_cast<uint32_t>(bodies_.size());
    auto integrate = [&](uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; ++i) {
            if (i == 0 || !bodies_[i].alive || bodies_[i].desc.motion != MotionType::Dynamic) continue;
            bodies_[i].linear_vel += gravity_ * dt;
            bodies_[i].desc.position += bodies_[i].linear_vel * dt;

            // Ground plane constraint y >= half_extent.y
            const float half_y = bodies_[i].desc.half_extents.y;
            if (bodies_[i].desc.position.y < half_y) {
                bodies_[i].desc.position.y = half_y;
                if (bodies_[i].linear_vel.y < 0.0f) {
                    bodies_[i].linear_vel.y = -bodies_[i].linear_vel.y * bodies_[i].desc.restitution;
                }
            }
        }
    };

    if (jobs && count > 64) {
        jobs->parallel_for(count, 64, integrate);
    } else {
        integrate(0, count);
    }
}

void PhysicsWorld::sync_to_ecs(EcsWorld& world) noexcept {
    for (size_t i = 1; i < bodies_.size(); ++i) {
        const Body& b = bodies_[i];
        if (!b.alive || b.desc.entity.is_null()) continue;
        if (Transform* t = world.try_get_mut<Transform>(b.desc.entity)) {
            t->position = b.desc.position;
            t->rotation = b.desc.rotation;
            t->dirty = 1;
        }
    }
}

void PhysicsWorld::raycast_batch(std::span<const RayQuery> queries, std::span<RaycastHit> out_hits, JobSystem* jobs) const noexcept {
    const uint32_t count = static_cast<uint32_t>(std::min(queries.size(), out_hits.size()));
    auto worker = [&](uint32_t begin, uint32_t end) {
        for (uint32_t q = begin; q < end; ++q) {
            RaycastHit best;
            best.distance = queries[q].max_distance;
            const Vec3 dir = queries[q].ray.direction.normalized();
            const Ray norm_ray{queries[q].ray.origin, dir};

            for (uint32_t b = 1; b < bodies_.size(); ++b) {
                if (!bodies_[b].alive) continue;
                float t = 0.0f;
                Vec3 n;
                if (intersect_ray_aabb(norm_ray, body_aabb(bodies_[b].desc), best.distance, t, n)) {
                    best.hit = true;
                    best.distance = t;
                    best.body_id = b;
                    best.entity = bodies_[b].desc.entity;
                    best.point = norm_ray.origin + dir * t;
                    best.normal = n;
                }
            }
            out_hits[q] = best;
        }
    };

    if (jobs && count >= 32) {
        jobs->parallel_for(count, 32, worker);
    } else {
        worker(0, count);
    }
}

uint32_t PhysicsWorld::overlap_sphere(const OverlapQuery& query, std::span<uint32_t> out_body_ids) const noexcept {
    uint32_t found = 0;
    const Aabb qbox{
        query.center - Vec3{query.radius, query.radius, query.radius},
        query.center + Vec3{query.radius, query.radius, query.radius},
    };
    for (uint32_t b = 1; b < bodies_.size(); ++b) {
        if (!bodies_[b].alive) continue;
        if (qbox.overlaps(body_aabb(bodies_[b].desc))) {
            if (found < out_body_ids.size()) {
                out_body_ids[found] = b;
            }
            ++found;
        }
    }
    return found;
}

void PhysicsWorld::sweep_batch(std::span<const SweepQuery> queries, std::span<RaycastHit> out_hits) const noexcept {
    const size_t count = std::min(queries.size(), out_hits.size());
    for (size_t q = 0; q < count; ++q) {
        RaycastHit best;
        best.distance = queries[q].max_distance;
        const Vec3 dir = queries[q].direction.normalized();
        const Ray ray{queries[q].origin, dir};
        const Vec3 inflate{queries[q].radius, queries[q].radius, queries[q].radius};

        for (uint32_t b = 1; b < bodies_.size(); ++b) {
            if (!bodies_[b].alive) continue;
            Aabb expanded = body_aabb(bodies_[b].desc);
            expanded.min -= inflate;
            expanded.max += inflate;
            float t = 0.0f;
            Vec3 n;
            if (intersect_ray_aabb(ray, expanded, best.distance, t, n)) {
                best.hit = true;
                best.distance = t;
                best.body_id = b;
                best.entity = bodies_[b].desc.entity;
                best.point = ray.origin + dir * t;
                best.normal = n;
            }
        }
        out_hits[q] = best;
    }
}

size_t PhysicsWorld::body_count() const noexcept {
    size_t n = 0;
    for (size_t i = 1; i < bodies_.size(); ++i) {
        if (bodies_[i].alive) ++n;
    }
    return n;
}

} // namespace moonlite::physics
