#pragma once

#include <atomic>
#include <cstdint>

namespace moonlite::script {

enum class UserdataTag : int {
    Entity = 1,
    MeshHandle = 2,
    TextureHandle = 3,
    AudioClip = 4,
    PhysicsBody = 5,
};

// Weak-reference counter interface for engine-owned GPU/Audio resources.
// Per ecs_luau_binding.md §1.2: GPU resources are owned by engine ResourceManagers,
// NOT by GC! Userdata dtor only decrements weak refcount and never touches Luau.
class ResourceHandleTarget {
public:
    virtual ~ResourceHandleTarget() noexcept = default;
    virtual void add_script_ref(uint32_t resource_id) noexcept = 0;
    virtual void release_script_ref(uint32_t resource_id) noexcept = 0;
    virtual void explicit_destroy(uint32_t resource_id) noexcept = 0;
    virtual bool is_alive(uint32_t resource_id) const noexcept = 0;
};

struct ResourceHandleBox {
    ResourceHandleTarget* pool{nullptr};
    uint32_t resource_id{0};
    UserdataTag tag{UserdataTag::MeshHandle};
    bool released{false};
};

} // namespace moonlite
