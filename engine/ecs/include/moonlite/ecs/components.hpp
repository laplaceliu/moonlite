#pragma once

#include "moonlite/core/math.hpp"
#include "moonlite/ecs/entity.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

namespace moonlite {

template <typename T>
concept TrivialComponent = std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>;

using ComponentId = uint32_t;

struct ComponentTypeInfo {
    ComponentId id{0};
    size_t size{0};
    size_t alignment{1};
    const char* name{""};
};

class ComponentRegistry {
public:
    static ComponentRegistry& instance() noexcept;

    template <TrivialComponent T>
    ComponentId get_or_register(const char* name = "") noexcept {
        static const ComponentId id = register_type(sizeof(T), alignof(T), name);
        return id;
    }

    const ComponentTypeInfo* find(ComponentId id) const noexcept;
    size_t count() const noexcept { return types_.size(); }

private:
    ComponentId register_type(size_t size, size_t alignment, const char* name) noexcept;
    std::vector<ComponentTypeInfo> types_;
};

template <TrivialComponent T>
inline ComponentId component_id() noexcept {
    return ComponentRegistry::instance().get_or_register<T>();
}

// Built-in 3D Engine Components
struct Transform {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{Quat::identity()};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    uint32_t dirty{1};

    void set(const float pos[3], const float rot[4]) noexcept {
        position = {pos[0], pos[1], pos[2]};
        rotation = Quat{rot[0], rot[1], rot[2], rot[3]}.normalized();
        dirty = 1;
    }
};

struct WorldTransform {
    Mat4 matrix{Mat4::identity()};
};

struct Parent {
    EntityId entity{EntityId::null()};
    uint16_t depth{0};
    uint16_t _pad{0};
};

struct Velocity {
    Vec3 linear{0.0f, 0.0f, 0.0f};
    Vec3 angular{0.0f, 0.0f, 0.0f};
};

struct MeshRenderer {
    uint32_t mesh_id{0};
    uint32_t material_id{0};
    uint32_t flags{1}; // bit 0: visible
};

struct RigidBodyComponent {
    uint32_t body_id{0};
    uint32_t shape_type{0};
    float mass{1.0f};
    uint8_t is_kinematic{0};
    uint8_t _pad[3]{};
};

struct RenderMaterial {
    Vec3 base_color{0.8f, 0.85f, 0.92f};
    float roughness{0.42f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    float metallic{0.25f};
    float alpha{1.0f};
    uint32_t bone_index{0};
};

} // namespace moonlite
