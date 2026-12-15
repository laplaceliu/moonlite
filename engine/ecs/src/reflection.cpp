#include "moonlite/ecs/reflection.hpp"

#include <cstddef>

namespace moonlite::ecs {

namespace {

template <typename T>
ComponentId register_named(const char* name) noexcept {
    return ComponentRegistry::instance().get_or_register<T>(name);
}

const FieldDesc kTransformFields[] = {
    {"position", "Position", static_cast<uint16_t>(offsetof(Transform, position)), sizeof(Vec3),
     FieldType::Vec3, 1, 0, nullptr, 0.0f, 0.0f, 0.1f, 0u},
    {"rotation", "Rotation", static_cast<uint16_t>(offsetof(Transform, rotation)), sizeof(Quat),
     FieldType::Quat, 1, 0, nullptr, 0.0f, 0.0f, 0.0f, 0u},
    {"scale", "Scale", static_cast<uint16_t>(offsetof(Transform, scale)), sizeof(Vec3),
     FieldType::Vec3, 1, 0, nullptr, 0.0f, 0.0f, 0.1f, 0u},
};

const FieldDesc kVelocityFields[] = {
    {"linear", "Linear", static_cast<uint16_t>(offsetof(Velocity, linear)), sizeof(Vec3),
     FieldType::Vec3, 1, 0, nullptr, 0.0f, 0.0f, 0.1f, 0u},
    {"angular", "Angular", static_cast<uint16_t>(offsetof(Velocity, angular)), sizeof(Vec3),
     FieldType::Vec3, 1, 0, nullptr, 0.0f, 0.0f, 0.1f, 0u},
};

const FieldDesc kMeshRendererFields[] = {
    {"mesh_id", "Mesh Id", static_cast<uint16_t>(offsetof(MeshRenderer, mesh_id)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, 0u},
    {"material_id", "Material Id", static_cast<uint16_t>(offsetof(MeshRenderer, material_id)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, 0u},
    {"flags", "Flags", static_cast<uint16_t>(offsetof(MeshRenderer, flags)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagHidden},
};

const FieldDesc kRenderMaterialFields[] = {
    {"base_color", "Base Color", static_cast<uint16_t>(offsetof(RenderMaterial, base_color)), sizeof(Vec3),
     FieldType::Color3, 1, 0, nullptr, 0.0f, 1.0f, 0.01f, 0u},
    {"roughness", "Roughness", static_cast<uint16_t>(offsetof(RenderMaterial, roughness)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 1.0f, 0.01f, 0u},
    {"emissive", "Emissive", static_cast<uint16_t>(offsetof(RenderMaterial, emissive)), sizeof(Vec3),
     FieldType::Color3, 1, 0, nullptr, 0.0f, 0.0f, 0.1f, 0u},
    {"metallic", "Metallic", static_cast<uint16_t>(offsetof(RenderMaterial, metallic)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 1.0f, 0.01f, 0u},
    {"alpha", "Alpha", static_cast<uint16_t>(offsetof(RenderMaterial, alpha)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 1.0f, 0.01f, 0u},
    {"bone_index", "Bone Index", static_cast<uint16_t>(offsetof(RenderMaterial, bone_index)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagHidden},
};

const FieldDesc kLightComponentFields[] = {
    {"color", "Color", static_cast<uint16_t>(offsetof(LightComponent, color)), sizeof(Vec3),
     FieldType::Color3, 1, 0, nullptr, 0.0f, 0.0f, 0.01f, 0u},
    {"intensity", "Intensity", static_cast<uint16_t>(offsetof(LightComponent, intensity)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 0.0f, 0.1f, 0u},
    {"radius", "Radius", static_cast<uint16_t>(offsetof(LightComponent, radius)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.1f, 0.0f, 0.1f, 0u},
    {"flags", "Flags", static_cast<uint16_t>(offsetof(LightComponent, flags)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagHidden},
};

const FieldDesc kAudioEmitterFields[] = {
    {"emitter_id", "Emitter Id", static_cast<uint16_t>(offsetof(AudioEmitterComponent, emitter_id)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagReadOnly | kFieldFlagHidden},
    {"gain", "Gain", static_cast<uint16_t>(offsetof(AudioEmitterComponent, gain)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 2.0f, 0.01f, 0u},
    {"frequency_hz", "Frequency", static_cast<uint16_t>(offsetof(AudioEmitterComponent, frequency_hz)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 20.0f, 20000.0f, 10.0f, 0u},
    {"min_distance", "Min Distance", static_cast<uint16_t>(offsetof(AudioEmitterComponent, min_distance)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.1f, 0.0f, 0.1f, 0u},
    {"max_distance", "Max Distance", static_cast<uint16_t>(offsetof(AudioEmitterComponent, max_distance)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.1f, 0.0f, 1.0f, 0u},
    {"loop", "Loop", static_cast<uint16_t>(offsetof(AudioEmitterComponent, loop)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 1.0f, 1.0f, 0u},
};

const FieldDesc kAnimatorFields[] = {
    {"animator_id", "Animator Id", static_cast<uint16_t>(offsetof(AnimatorComponent, animator_id)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagReadOnly},
    {"speed", "Speed", static_cast<uint16_t>(offsetof(AnimatorComponent, speed)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 0.0f, 0.05f, 0u},
    {"flags", "Flags", static_cast<uint16_t>(offsetof(AnimatorComponent, flags)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagHidden},
};

const FieldDesc kScriptComponentFields[] = {
    {"module", "Module", static_cast<uint16_t>(offsetof(ScriptComponent, module)), sizeof(ScriptComponent::module),
     FieldType::StringFixed, 1, 0, nullptr, 0.0f, 0.0f, 0.0f, 0u},
    {"flags", "Flags", static_cast<uint16_t>(offsetof(ScriptComponent, flags)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagHidden},
};

const FieldDesc kRigidBodyFields[] = {
    {"body_id", "Body Id", static_cast<uint16_t>(offsetof(RigidBodyComponent, body_id)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, kFieldFlagReadOnly | kFieldFlagHidden},
    {"shape_type", "Shape", static_cast<uint16_t>(offsetof(RigidBodyComponent, shape_type)), sizeof(uint32_t),
     FieldType::UInt32, 1, 0, nullptr, 0.0f, 0.0f, 1.0f, 0u},
    {"mass", "Mass", static_cast<uint16_t>(offsetof(RigidBodyComponent, mass)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 0.0f, 0.1f, 0u},
    {"is_kinematic", "Kinematic", static_cast<uint16_t>(offsetof(RigidBodyComponent, is_kinematic)), sizeof(uint8_t),
     FieldType::Bool, 1, 0, nullptr, 0.0f, 0.0f, 0.0f, 0u},
    {"is_sensor", "Sensor", static_cast<uint16_t>(offsetof(RigidBodyComponent, is_sensor)), sizeof(uint8_t),
     FieldType::Bool, 1, 0, nullptr, 0.0f, 0.0f, 0.0f, 0u},
    {"motion", "Motion", static_cast<uint16_t>(offsetof(RigidBodyComponent, motion)), sizeof(uint8_t),
     FieldType::Bool, 1, 0, nullptr, 0.0f, 0.0f, 0.0f, kFieldFlagHidden},
    {"half_extents", "Half Extents", static_cast<uint16_t>(offsetof(RigidBodyComponent, half_extents)), sizeof(Vec3),
     FieldType::Vec3, 1, 0, nullptr, 0.05f, 0.0f, 0.05f, 0u},
    {"restitution", "Restitution", static_cast<uint16_t>(offsetof(RigidBodyComponent, restitution)), sizeof(float),
     FieldType::Float, 1, 0, nullptr, 0.0f, 1.0f, 0.01f, 0u},
};

#undef ML_FIELD

template <typename T>
const ComponentSchema& make_schema(const char* name, const FieldDesc* fields, size_t count) noexcept {
    static const ComponentSchema schema{
        register_named<T>(name), name, sizeof(T), fields, count};
    return schema;
}

} // namespace

const ComponentSchema& Reflect<Transform>::schema() noexcept {
    return make_schema<Transform>("Transform", kTransformFields,
                                  sizeof(kTransformFields) / sizeof(kTransformFields[0]));
}
const ComponentSchema& Reflect<Velocity>::schema() noexcept {
    return make_schema<Velocity>("Velocity", kVelocityFields,
                                 sizeof(kVelocityFields) / sizeof(kVelocityFields[0]));
}
const ComponentSchema& Reflect<MeshRenderer>::schema() noexcept {
    return make_schema<MeshRenderer>("MeshRenderer", kMeshRendererFields,
                                     sizeof(kMeshRendererFields) / sizeof(kMeshRendererFields[0]));
}
const ComponentSchema& Reflect<RenderMaterial>::schema() noexcept {
    return make_schema<RenderMaterial>("RenderMaterial", kRenderMaterialFields,
                                       sizeof(kRenderMaterialFields) / sizeof(kRenderMaterialFields[0]));
}
const ComponentSchema& Reflect<LightComponent>::schema() noexcept {
    return make_schema<LightComponent>("LightComponent", kLightComponentFields,
                                       sizeof(kLightComponentFields) / sizeof(kLightComponentFields[0]));
}
const ComponentSchema& Reflect<AudioEmitterComponent>::schema() noexcept {
    return make_schema<AudioEmitterComponent>("AudioEmitterComponent", kAudioEmitterFields,
                                              sizeof(kAudioEmitterFields) / sizeof(kAudioEmitterFields[0]));
}
const ComponentSchema& Reflect<AnimatorComponent>::schema() noexcept {
    return make_schema<AnimatorComponent>("AnimatorComponent", kAnimatorFields,
                                          sizeof(kAnimatorFields) / sizeof(kAnimatorFields[0]));
}
const ComponentSchema& Reflect<ScriptComponent>::schema() noexcept {
    return make_schema<ScriptComponent>("ScriptComponent", kScriptComponentFields,
                                        sizeof(kScriptComponentFields) / sizeof(kScriptComponentFields[0]));
}
const ComponentSchema& Reflect<RigidBodyComponent>::schema() noexcept {
    return make_schema<RigidBodyComponent>("RigidBodyComponent", kRigidBodyFields,
                                           sizeof(kRigidBodyFields) / sizeof(kRigidBodyFields[0]));
}

std::span<const ComponentSchema> all_component_schemas() noexcept {
    static const ComponentSchema kSchemas[] = {
        schema_of<Transform>(),         schema_of<Velocity>(),
        schema_of<MeshRenderer>(),      schema_of<RenderMaterial>(),
        schema_of<LightComponent>(),    schema_of<AudioEmitterComponent>(),
        schema_of<AnimatorComponent>(), schema_of<ScriptComponent>(),
        schema_of<RigidBodyComponent>(),
    };
    return std::span<const ComponentSchema>(kSchemas);
}

const ComponentSchema* find_component_schema(std::string_view name) noexcept {
    for (const auto& s : all_component_schemas()) {
        if (name == s.name) return &s;
    }
    return nullptr;
}

const ComponentSchema* find_component_schema(ComponentId id) noexcept {
    for (const auto& s : all_component_schemas()) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

const FieldDesc* find_field(const ComponentSchema& schema, std::string_view name) noexcept {
    for (size_t i = 0; i < schema.field_count; ++i) {
        if (name == schema.fields[i].name) return &schema.fields[i];
    }
    return nullptr;
}

} // namespace moonlite::ecs
