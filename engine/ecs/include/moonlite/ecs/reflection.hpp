#pragma once

#include "moonlite/ecs/components.hpp"

#include <cstdint>
#include <span>
#include <string_view>

namespace moonlite::ecs {

// RTTI-free static field reflection table shared by the Inspector, EditorCommandBus
// (component add/remove/setField) and the Studio schema export.
enum class FieldType : uint8_t {
    Bool = 0,
    Int32,
    UInt32,
    Float,
    Vec3,
    Quat,
    Color3,
    Color4,
    Enum,
    StringFixed,
    AssetRef,
    EntityId,
    Unknown,
};

inline constexpr uint32_t kFieldFlagReadOnly = 1u << 0;
inline constexpr uint32_t kFieldFlagHidden = 1u << 1;

struct EnumValueDesc {
    int32_t value{0};
    const char* label{""};
};

struct FieldDesc {
    const char* name{""};       // serialized / command field key, e.g. "position"
    const char* label{""};      // UI label
    uint16_t offset{0};         // offsetof(Component, field)
    uint16_t size{0};           // sizeof(field)
    FieldType type{FieldType::Unknown};
    uint16_t array_count{1};    // fixed array element count
    uint16_t enum_count{0};
    const EnumValueDesc* enums{nullptr};
    float min_value{0.0f};
    float max_value{0.0f};      // max <= min means unbounded
    float step{0.0f};
    uint32_t flags{0};
};

struct ComponentSchema {
    ComponentId id{0};
    const char* name{""};
    size_t size{0};
    const FieldDesc* fields{nullptr};
    size_t field_count{0};
};

template <typename T>
struct Reflect;

template <>
struct Reflect<Transform> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<Velocity> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<MeshRenderer> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<RenderMaterial> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<LightComponent> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<AudioEmitterComponent> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<AnimatorComponent> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<ScriptComponent> {
    static const ComponentSchema& schema() noexcept;
};
template <>
struct Reflect<RigidBodyComponent> {
    static const ComponentSchema& schema() noexcept;
};

template <typename T>
inline const ComponentSchema& schema_of() noexcept {
    return Reflect<T>::schema();
}

// Runtime lookup over all registered built-in component schemas.
std::span<const ComponentSchema> all_component_schemas() noexcept;
const ComponentSchema* find_component_schema(std::string_view name) noexcept;
const ComponentSchema* find_component_schema(ComponentId id) noexcept;
const FieldDesc* find_field(const ComponentSchema& schema, std::string_view name) noexcept;

} // namespace moonlite::ecs
