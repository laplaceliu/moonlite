#include "moonlite/editor/reflection_export.hpp"

#include "moonlite/ecs/reflection.hpp"

#include <cstdio>
#include <string>

namespace moonlite::editor {

namespace {

const char* field_type_name(ecs::FieldType type) noexcept {
    switch (type) {
        case ecs::FieldType::Bool: return "Bool";
        case ecs::FieldType::Int32: return "Int32";
        case ecs::FieldType::UInt32: return "UInt32";
        case ecs::FieldType::Float: return "Float";
        case ecs::FieldType::Vec3: return "Vec3";
        case ecs::FieldType::Quat: return "Quat";
        case ecs::FieldType::Color3: return "Color3";
        case ecs::FieldType::Color4: return "Color4";
        case ecs::FieldType::Enum: return "Enum";
        case ecs::FieldType::StringFixed: return "StringFixed";
        case ecs::FieldType::AssetRef: return "AssetRef";
        case ecs::FieldType::EntityId: return "EntityId";
        case ecs::FieldType::Unknown: return "Unknown";
    }
    return "Unknown";
}

void append_escaped(std::string& out, const char* text) noexcept {
    out.push_back('"');
    if (text) {
        for (const char* p = text; *p; ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
    }
    out.push_back('"');
}

void append_float(std::string& out, float v) noexcept {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(v));
    out += buf;
}

} // namespace

std::string export_reflection_schema_json() noexcept {
    std::string out;
    out.reserve(8192);
    out += "{\"schemaVersion\":1,\"components\":[";
    const auto schemas = ecs::all_component_schemas();
    for (size_t ci = 0; ci < schemas.size(); ++ci) {
        if (ci > 0) out.push_back(',');
        const auto& schema = schemas[ci];
        out += "{\"id\":";
        out += std::to_string(schema.id);
        out += ",\"name\":";
        append_escaped(out, schema.name);
        out += ",\"size\":";
        out += std::to_string(schema.size);
        out += ",\"fields\":[";
        for (size_t fi = 0; fi < schema.field_count; ++fi) {
            if (fi > 0) out.push_back(',');
            const auto& f = schema.fields[fi];
            out += "{\"name\":";
            append_escaped(out, f.name);
            out += ",\"label\":";
            append_escaped(out, f.label);
            out += ",\"type\":";
            append_escaped(out, field_type_name(f.type));
            out += ",\"offset\":";
            out += std::to_string(f.offset);
            out += ",\"size\":";
            out += std::to_string(f.size);
            out += ",\"arrayCount\":";
            out += std::to_string(f.array_count);
            out += ",\"min\":";
            append_float(out, f.min_value);
            out += ",\"max\":";
            append_float(out, f.max_value);
            out += ",\"step\":";
            append_float(out, f.step);
            out += ",\"flags\":";
            out += std::to_string(f.flags);
            if (f.enum_count > 0 && f.enums) {
                out += ",\"enums\":[";
                for (uint16_t ei = 0; ei < f.enum_count; ++ei) {
                    if (ei > 0) out.push_back(',');
                    out += "{\"value\":";
                    out += std::to_string(f.enums[ei].value);
                    out += ",\"label\":";
                    append_escaped(out, f.enums[ei].label);
                    out.push_back('}');
                }
                out.push_back(']');
            }
            out.push_back('}');
        }
        out += "]}";
    }
    out += "]}";
    return out;
}

} // namespace moonlite::editor
