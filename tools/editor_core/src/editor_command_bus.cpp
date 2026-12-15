#include "moonlite/editor/editor_command_bus.hpp"

#include "moonlite/ecs/reflection.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>

namespace moonlite::editor {

namespace {

// ---------------------------------------------------------------------------
// Minimal JSON DOM + parser/serializer (no exceptions, no RTTI)
// ---------------------------------------------------------------------------

struct JsonValue {
    enum class Type : uint8_t { Null = 0, Bool, Number, String, Array, Object };
    Type type{Type::Null};
    bool boolean{false};
    double number{0.0};
    std::string str;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;

    const JsonValue* find(std::string_view key) const noexcept {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : object) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }
    bool is_object() const noexcept { return type == Type::Object; }
    bool is_array() const noexcept { return type == Type::Array; }
    bool is_string() const noexcept { return type == Type::String; }
    bool is_number() const noexcept { return type == Type::Number; }
    bool is_bool() const noexcept { return type == Type::Bool; }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) noexcept : s_(input) {}

    bool parse(JsonValue& out) noexcept {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == s_.size();
    }

private:
    void skip_ws() noexcept {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool parse_value(JsonValue& out, int depth) noexcept {
        if (depth > 32 || pos_ >= s_.size()) return false;
        skip_ws();
        if (pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return parse_string(out.str);
        }
        if (c == 't' && s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.type = JsonValue::Type::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f' && s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.type = JsonValue::Type::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n' && s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.type = JsonValue::Type::Null;
            return true;
        }
        return parse_number(out);
    }

    bool parse_number(JsonValue& out) noexcept {
        const size_t start = pos_;
        if (pos_ < s_.size() && (s_[pos_] == '-' || s_[pos_] == '+')) ++pos_;
        bool any = false;
        while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') { ++pos_; any = true; }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') { ++pos_; any = true; }
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '-' || s_[pos_] == '+')) ++pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (!any) return false;
        const std::string token(s_.substr(start, pos_ - start));
        char* end = nullptr;
        const double v = std::strtod(token.c_str(), &end);
        if (!end || *end != '\0' || !std::isfinite(v)) return false;
        out.type = JsonValue::Type::Number;
        out.number = v;
        return true;
    }

    static int hex_digit(char c) noexcept {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    bool parse_string(std::string& out) noexcept {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) return false;
            const char esc = s_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) return false;
                    int code = 0;
                    for (int i = 0; i < 4; ++i) {
                        const int d = hex_digit(s_[pos_ + i]);
                        if (d < 0) return false;
                        code = (code << 4) | d;
                    }
                    pos_ += 4;
                    if (code < 0x80) {
                        out.push_back(static_cast<char>(code));
                    } else if (code < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    }
                    break;
                }
                default:
                    return false;
            }
        }
        return false;
    }

    bool parse_array(JsonValue& out, int depth) noexcept {
        out.type = JsonValue::Type::Array;
        ++pos_; // '['
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
        while (pos_ < s_.size()) {
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            out.array.push_back(std::move(val));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            return false;
        }
        return false;
    }

    bool parse_object(JsonValue& out, int depth) noexcept {
        out.type = JsonValue::Type::Object;
        ++pos_; // '{'
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
        while (pos_ < s_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            out.object.emplace_back(std::move(key), std::move(val));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            return false;
        }
        return false;
    }

    std::string_view s_;
    size_t pos_{0};
};

void append_json_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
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
                    out.push_back(ch);
                }
                break;
        }
    }
    out.push_back('"');
}

void serialize_json_into(const JsonValue& v, std::string& out) {
    switch (v.type) {
        case JsonValue::Type::Null: out += "null"; break;
        case JsonValue::Type::Bool: out += v.boolean ? "true" : "false"; break;
        case JsonValue::Type::Number: {
            char buf[40];
            std::snprintf(buf, sizeof(buf), "%.12g", v.number);
            out += buf;
            break;
        }
        case JsonValue::Type::String: append_json_string(out, v.str); break;
        case JsonValue::Type::Array:
            out.push_back('[');
            for (size_t i = 0; i < v.array.size(); ++i) {
                if (i > 0) out.push_back(',');
                serialize_json_into(v.array[i], out);
            }
            out.push_back(']');
            break;
        case JsonValue::Type::Object:
            out.push_back('{');
            for (size_t i = 0; i < v.object.size(); ++i) {
                if (i > 0) out.push_back(',');
                append_json_string(out, v.object[i].first);
                out.push_back(':');
                serialize_json_into(v.object[i].second, out);
            }
            out.push_back('}');
            break;
    }
}

std::string serialize_json(const JsonValue& v) {
    std::string out;
    serialize_json_into(v, out);
    return out;
}

bool get_number_member(const JsonValue& obj, std::string_view key, double& out) noexcept {
    const JsonValue* v = obj.find(key);
    if (!v || !v->is_number()) return false;
    out = v->number;
    return true;
}

bool read_vec3(const JsonValue& v, Vec3& out) noexcept {
    if (!v.is_array() || v.array.size() < 3) return false;
    for (int i = 0; i < 3; ++i) {
        if (!v.array[static_cast<size_t>(i)].is_number()) return false;
    }
    out.x = static_cast<float>(v.array[0].number);
    out.y = static_cast<float>(v.array[1].number);
    out.z = static_cast<float>(v.array[2].number);
    return true;
}

bool read_quat(const JsonValue& v, Quat& out) noexcept {
    if (!v.is_array() || v.array.size() < 4) return false;
    for (int i = 0; i < 4; ++i) {
        if (!v.array[static_cast<size_t>(i)].is_number()) return false;
    }
    out.x = static_cast<float>(v.array[0].number);
    out.y = static_cast<float>(v.array[1].number);
    out.z = static_cast<float>(v.array[2].number);
    out.w = static_cast<float>(v.array[3].number);
    const Quat n = out.normalized();
    if (std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z) + std::fabs(n.w) > 1e-6f) out = n;
    return true;
}

bool apply_transform_args(const JsonValue& args, Transform& transform) noexcept {
    if (!args.is_object()) return false;
    if (const JsonValue* p = args.find("position")) {
        if (!read_vec3(*p, transform.position)) return false;
    }
    if (const JsonValue* r = args.find("rotation")) {
        if (!read_quat(*r, transform.rotation)) return false;
    }
    if (const JsonValue* s = args.find("scale")) {
        if (!read_vec3(*s, transform.scale)) return false;
    }
    transform.dirty = 1;
    return true;
}

bool write_field_value(std::byte* base, const ecs::FieldDesc& field, const JsonValue& value) noexcept {
    std::byte* dst = base + field.offset;
    const auto clamp_float = [&](float v) noexcept -> float {
        if (field.max_value > field.min_value) {
            return std::clamp(v, field.min_value, field.max_value);
        }
        return v;
    };
    switch (field.type) {
        case ecs::FieldType::Bool: {
            bool b = false;
            if (value.is_bool()) b = value.boolean;
            else if (value.is_number()) b = value.number != 0.0;
            else return false;
            const uint8_t raw = b ? 1u : 0u;
            std::memcpy(dst, &raw, 1);
            return true;
        }
        case ecs::FieldType::Int32:
        case ecs::FieldType::Enum:
        case ecs::FieldType::EntityId: {
            if (!value.is_number()) return false;
            const int32_t raw = static_cast<int32_t>(value.number);
            std::memcpy(dst, &raw, sizeof(raw));
            return true;
        }
        case ecs::FieldType::UInt32: {
            if (!value.is_number() || value.number < 0.0) return false;
            const uint32_t raw = static_cast<uint32_t>(value.number);
            std::memcpy(dst, &raw, sizeof(raw));
            return true;
        }
        case ecs::FieldType::Float: {
            if (!value.is_number()) return false;
            const float raw = clamp_float(static_cast<float>(value.number));
            std::memcpy(dst, &raw, sizeof(raw));
            return true;
        }
        case ecs::FieldType::Vec3:
        case ecs::FieldType::Color3: {
            Vec3 v{};
            if (!read_vec3(value, v)) return false;
            v.x = clamp_float(v.x);
            v.y = clamp_float(v.y);
            v.z = clamp_float(v.z);
            std::memcpy(dst, &v, sizeof(v));
            return true;
        }
        case ecs::FieldType::Quat: {
            Quat q{};
            if (!read_quat(value, q)) return false;
            std::memcpy(dst, &q, sizeof(q));
            return true;
        }
        case ecs::FieldType::Color4: {
            if (!value.is_array() || value.array.size() < 4) return false;
            float rgba[4]{};
            for (int i = 0; i < 4; ++i) {
                if (!value.array[static_cast<size_t>(i)].is_number()) return false;
                rgba[i] = clamp_float(static_cast<float>(value.array[static_cast<size_t>(i)].number));
            }
            std::memcpy(dst, rgba, sizeof(rgba));
            return true;
        }
        case ecs::FieldType::StringFixed: {
            if (!value.is_string()) return false;
            std::memset(dst, 0, field.size);
            const size_t n = std::min(value.str.size(), static_cast<size_t>(field.size > 0 ? field.size - 1 : 0));
            if (n > 0) std::memcpy(dst, value.str.data(), n);
            return true;
        }
        case ecs::FieldType::AssetRef:
        case ecs::FieldType::Unknown:
            return false;
    }
    return false;
}

std::string_view command_type_name(CommandType type) noexcept {
    switch (type) {
        case CommandType::EntityCreate: return "EntityCreate";
        case CommandType::EntityDestroy: return "EntityDestroy";
        case CommandType::EntityRename: return "EntityRename";
        case CommandType::EntitySetParent: return "EntitySetParent";
        case CommandType::TransformSet: return "TransformSet";
        case CommandType::ComponentAdd: return "ComponentAdd";
        case CommandType::ComponentRemove: return "ComponentRemove";
        case CommandType::ComponentSetField: return "ComponentSetField";
        case CommandType::SelectionSet: return "SelectionSet";
        case CommandType::SceneLoad: return "SceneLoad";
        case CommandType::PlayEnter: return "PlayEnter";
        case CommandType::PlayExit: return "PlayExit";
        case CommandType::PlayPause: return "PlayPause";
        case CommandType::PlayStep: return "PlayStep";
        case CommandType::ScriptReload: return "ScriptReload";
        case CommandType::Custom: return "Custom";
    }
    return "Custom";
}

bool parse_command_type(std::string_view text, CommandType& out) noexcept {
    const auto eq = [&](std::string_view a, std::string_view b) { return text == a || text == b; };
    if (eq("EntityCreate", "entity.create") || text == "entity_create") { out = CommandType::EntityCreate; return true; }
    if (eq("EntityDestroy", "entity.destroy") || text == "entity_destroy") { out = CommandType::EntityDestroy; return true; }
    if (eq("EntityRename", "entity.rename") || text == "entity_rename") { out = CommandType::EntityRename; return true; }
    if (eq("EntitySetParent", "entity.setParent") || text == "entity_set_parent") { out = CommandType::EntitySetParent; return true; }
    if (eq("TransformSet", "transform.set") || text == "transform_set") { out = CommandType::TransformSet; return true; }
    if (eq("ComponentAdd", "component.add") || text == "component_add") { out = CommandType::ComponentAdd; return true; }
    if (eq("ComponentRemove", "component.remove") || text == "component_remove") { out = CommandType::ComponentRemove; return true; }
    if (eq("ComponentSetField", "component.setField") || text == "component_set_field") { out = CommandType::ComponentSetField; return true; }
    if (eq("SelectionSet", "selection.set") || text == "selection_set") { out = CommandType::SelectionSet; return true; }
    if (eq("SceneLoad", "scene.load") || text == "scene_load") { out = CommandType::SceneLoad; return true; }
    if (eq("PlayEnter", "play.enter") || text == "play_enter") { out = CommandType::PlayEnter; return true; }
    if (eq("PlayExit", "play.exit") || text == "play_exit") { out = CommandType::PlayExit; return true; }
    if (eq("PlayPause", "play.pause") || text == "play_pause") { out = CommandType::PlayPause; return true; }
    if (eq("PlayStep", "play.step") || text == "play_step") { out = CommandType::PlayStep; return true; }
    if (eq("ScriptReload", "script.reload") || text == "script_reload") { out = CommandType::ScriptReload; return true; }
    if (text == "Custom" || text == "custom") { out = CommandType::Custom; return true; }
    return false;
}

bool parse_entity_ref(const JsonValue* value, EntityRef& out) noexcept {
    if (!value || value->type == JsonValue::Type::Null) {
        out = EntityRef{};
        return true;
    }
    if (!value->is_object()) return false;
    double index = 0.0;
    double gen = 0.0;
    if (!get_number_member(*value, "index", index) || !get_number_member(*value, "generation", gen)) {
        return false;
    }
    if (index < 0.0 || gen < 0.0 || index > 1073741823.0 || gen > 4095.0) return false;
    out.index = static_cast<uint32_t>(index);
    out.generation = static_cast<uint32_t>(gen);
    return true;
}

std::string default_label(const EditorCommand& cmd) noexcept {
    switch (cmd.type) {
        case CommandType::EntityCreate: return "Create Entity";
        case CommandType::EntityDestroy: return "Destroy Entity";
        case CommandType::EntityRename: return "Rename Entity";
        case CommandType::EntitySetParent: return "Reparent Entity";
        case CommandType::TransformSet: return "Move Entity";
        case CommandType::ComponentAdd: return "Add Component";
        case CommandType::ComponentRemove: return "Remove Component";
        case CommandType::ComponentSetField: return "Set Property";
        case CommandType::SelectionSet: return "Select";
        case CommandType::SceneLoad: return "Load Scene";
        case CommandType::PlayEnter: return "Play";
        case CommandType::PlayExit: return "Eject";
        case CommandType::PlayPause: return "Pause";
        case CommandType::PlayStep: return "Step";
        case CommandType::ScriptReload: return "Reload Script";
        case CommandType::Custom: return "Command";
    }
    return "Command";
}

bool is_undoable_command(CommandType type) noexcept {
    switch (type) {
        case CommandType::SelectionSet:
        case CommandType::PlayEnter:
        case CommandType::PlayExit:
        case CommandType::PlayPause:
        case CommandType::PlayStep:
        case CommandType::ScriptReload:
            return false;
        default:
            return true;
    }
}

} // namespace

EditorCommandBus::EditorCommandBus(EcsWorld& world, EditorSession& editor) noexcept
    : world_(world), editor_(editor) {}

uint64_t EditorCommandBus::now_ms() const noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

EntityId EditorCommandBus::resolve_entity(const EntityRef& ref) const noexcept {
    if (ref.is_null()) return EntityId::null();
    const EntityId id = ref.to_entity_id();
    return world_.is_alive(id) ? id : EntityId::null();
}

bool EditorCommandBus::begin_transaction(std::string_view label) noexcept {
    if (in_transaction_) return false;
    in_transaction_ = true;
    txn_label_ = label.empty() ? std::string("Transaction") : std::string(label);
    txn_before_ = editor_.capture_scene("History");
    txn_before_ids_ = editor_.scene_entity_ids();
    txn_before_selection_ = editor_.selected_scene_index();
    txn_command_count_ = 0;
    return true;
}

void EditorCommandBus::abort_transaction() noexcept {
    if (!in_transaction_) return;
    editor_.restore_history_snapshot(txn_before_, txn_before_ids_, txn_before_selection_);
    in_transaction_ = false;
    txn_label_.clear();
    txn_before_ids_.clear();
    txn_command_count_ = 0;
}

bool EditorCommandBus::commit_transaction() noexcept {
    if (!in_transaction_) return false;
    in_transaction_ = false;
    if (txn_command_count_ == 0) {
        txn_label_.clear();
        return true;
    }
    HistoryEntry entry;
    entry.label = txn_label_;
    entry.before = std::move(txn_before_);
    entry.before_ids = std::move(txn_before_ids_);
    entry.before_selection = txn_before_selection_;
    entry.after = editor_.capture_scene("History");
    entry.after_ids = editor_.scene_entity_ids();
    entry.after_selection = editor_.selected_scene_index();
    entry.timestamp_ms = now_ms();
    txn_label_.clear();
    txn_before_ids_.clear();
    txn_command_count_ = 0;
    push_history(std::move(entry), false);
    return true;
}

void EditorCommandBus::push_history(HistoryEntry entry, bool allow_merge) noexcept {
    if (cursor_ < history_.size()) {
        history_.resize(cursor_);
    }
    if (allow_merge && !entry.merge_key.empty() && cursor_ > 0 && cursor_ == history_.size()) {
        HistoryEntry& prev = history_[cursor_ - 1];
        if (prev.merge_key == entry.merge_key &&
            entry.timestamp_ms >= prev.timestamp_ms &&
            entry.timestamp_ms - prev.timestamp_ms <= merge_window_ms_) {
            prev.after = std::move(entry.after);
            prev.after_ids = std::move(entry.after_ids);
            prev.after_selection = entry.after_selection;
            prev.timestamp_ms = entry.timestamp_ms;
            return;
        }
    }
    history_.push_back(std::move(entry));
    cursor_ = history_.size();
}

void EditorCommandBus::clear_history() noexcept {
    history_.clear();
    cursor_ = 0;
    in_transaction_ = false;
    txn_command_count_ = 0;
}

std::vector<std::string> EditorCommandBus::undo_labels() const noexcept {
    std::vector<std::string> labels;
    labels.reserve(cursor_);
    for (size_t i = 0; i < cursor_ && i < history_.size(); ++i) {
        labels.push_back(history_[i].label);
    }
    return labels;
}

bool EditorCommandBus::undo() noexcept {
    if (cursor_ == 0 || history_.empty()) return false;
    const HistoryEntry& entry = history_[cursor_ - 1];
    editor_.restore_history_snapshot(entry.before, entry.before_ids, entry.before_selection);
    --cursor_;
    return true;
}

bool EditorCommandBus::redo() noexcept {
    if (cursor_ >= history_.size()) return false;
    const HistoryEntry& entry = history_[cursor_];
    editor_.restore_history_snapshot(entry.after, entry.after_ids, entry.after_selection);
    ++cursor_;
    return true;
}

bool EditorCommandBus::execute_one(const EditorCommand& cmd, std::string& error) noexcept {
    if (cmd.type == CommandType::SelectionSet) {
        if (cmd.entity.is_null()) {
            editor_.clear_selection();
            return true;
        }
        const EntityId id = resolve_entity(cmd.entity);
        if (id.is_null()) {
            error = "SelectionSet: entity is not alive";
            return false;
        }
        editor_.select(id);
        return true;
    }

    const bool runtime_control = cmd.type == CommandType::PlayEnter ||
                                cmd.type == CommandType::PlayExit ||
                                cmd.type == CommandType::PlayPause ||
                                cmd.type == CommandType::PlayStep ||
                                cmd.type == CommandType::ScriptReload;
    if (editor_.is_playing() && !runtime_control) {
        error = "commands are disabled during Play mode";
        return false;
    }

    JsonValue args;
    const std::string_view args_text = cmd.json_args.empty() ? std::string_view("{}") : std::string_view(cmd.json_args);
    JsonParser args_parser(args_text);
    if (!args_parser.parse(args)) {
        error = "invalid jsonArgs";
        return false;
    }

    switch (cmd.type) {
        case CommandType::EntityCreate: {
            std::string name = "Entity";
            Transform transform{};
            if (args.is_object()) {
                if (const JsonValue* n = args.find("name")) {
                    if (!n->is_string()) { error = "EntityCreate: name must be string"; return false; }
                    name = n->str;
                }
                if (!apply_transform_args(args, transform)) {
                    error = "EntityCreate: invalid transform arguments";
                    return false;
                }
            } else if (!args.is_object() && args.type != JsonValue::Type::Null) {
                error = "EntityCreate: jsonArgs must be an object";
                return false;
            }
            const EntityId id = editor_.create_entity(name, transform);
            if (id.is_null()) { error = "EntityCreate: spawn failed"; return false; }
            if (args.is_object()) {
                double mesh_id = 0.0;
                double material_id = 0.0;
                const bool has_mesh = get_number_member(args, "mesh_id", mesh_id);
                const bool has_mat = get_number_member(args, "material_id", material_id);
                if (has_mesh || has_mat) {
                    (void)editor_.attach_mesh(
                        id, static_cast<uint32_t>(std::max(0.0, mesh_id)),
                        static_cast<uint32_t>(std::max(0.0, material_id)));
                }
            }
            editor_.select(id);
            return true;
        }
        case CommandType::EntityDestroy: {
            const EntityId id = resolve_entity(cmd.entity);
            if (id.is_null()) { error = "EntityDestroy: entity is not alive"; return false; }
            if (!editor_.destroy_entity(id)) { error = "EntityDestroy failed"; return false; }
            return true;
        }
        case CommandType::EntityRename: {
            const EntityId id = resolve_entity(cmd.entity);
            if (id.is_null()) { error = "EntityRename: entity is not alive"; return false; }
            const JsonValue* n = args.find("name");
            if (!n || !n->is_string()) { error = "EntityRename: jsonArgs.name required"; return false; }
            if (!editor_.set_entity_name(id, n->str)) { error = "EntityRename failed"; return false; }
            return true;
        }
        case CommandType::EntitySetParent: {
            const EntityId child = resolve_entity(cmd.entity);
            if (child.is_null()) { error = "EntitySetParent: child is not alive"; return false; }
            EntityId parent = EntityId::null();
            if (!cmd.parent.is_null()) {
                parent = resolve_entity(cmd.parent);
                if (parent.is_null()) { error = "EntitySetParent: parent is not alive"; return false; }
            }
            if (!editor_.set_parent(child, parent)) { error = "EntitySetParent failed"; return false; }
            return true;
        }
        case CommandType::TransformSet: {
            const EntityId id = resolve_entity(cmd.entity);
            if (id.is_null()) { error = "TransformSet: entity is not alive"; return false; }
            Transform* current = world_.try_get_mut<Transform>(id);
            if (!current) { error = "TransformSet: entity has no Transform"; return false; }
            Transform next = *current;
            if (!args.is_object() || !apply_transform_args(args, next)) {
                error = "TransformSet: invalid jsonArgs";
                return false;
            }
            if (!editor_.set_transform(id, next, false)) { error = "TransformSet failed"; return false; }
            return true;
        }
        case CommandType::ComponentAdd: {
            const EntityId id = resolve_entity(cmd.entity);
            if (id.is_null()) { error = "ComponentAdd: entity is not alive"; return false; }
            const ecs::ComponentSchema* schema = ecs::find_component_schema(cmd.component);
            if (!schema) { error = "ComponentAdd: unknown component"; return false; }
            std::vector<std::byte> bytes(schema->size);
            if (!args.is_object()) { error = "ComponentAdd: jsonArgs must be an object"; return false; }
            for (const auto& kv : args.object) {
                const ecs::FieldDesc* field = ecs::find_field(*schema, kv.first);
                if (!field) { error = "ComponentAdd: unknown field '" + kv.first + "'"; return false; }
                if ((field->flags & ecs::kFieldFlagReadOnly) != 0u) {
                    error = "ComponentAdd: field '" + kv.first + "' is read-only";
                    return false;
                }
                if (!write_field_value(bytes.data(), *field, kv.second)) {
                    error = "ComponentAdd: invalid value for field '" + kv.first + "'";
                    return false;
                }
            }
            if (!world_.add_component_raw(id, schema->id, bytes)) {
                error = "ComponentAdd: failed to add component";
                return false;
            }
            return true;
        }
        case CommandType::ComponentRemove: {
            const EntityId id = resolve_entity(cmd.entity);
            if (id.is_null()) { error = "ComponentRemove: entity is not alive"; return false; }
            const ecs::ComponentSchema* schema = ecs::find_component_schema(cmd.component);
            if (!schema) { error = "ComponentRemove: unknown component"; return false; }
            if (!world_.remove_component_raw(id, schema->id)) {
                error = "ComponentRemove: component not present";
                return false;
            }
            if (std::string_view(schema->name) == "Transform") editor_.clear_selection();
            return true;
        }
        case CommandType::ComponentSetField: {
            const EntityId id = resolve_entity(cmd.entity);
            if (id.is_null()) { error = "ComponentSetField: entity is not alive"; return false; }
            const ecs::ComponentSchema* schema = ecs::find_component_schema(cmd.component);
            if (!schema) { error = "ComponentSetField: unknown component"; return false; }
            const ecs::FieldDesc* field = ecs::find_field(*schema, cmd.field);
            if (!field) { error = "ComponentSetField: unknown field"; return false; }
            if ((field->flags & ecs::kFieldFlagReadOnly) != 0u) {
                error = "ComponentSetField: field is read-only";
                return false;
            }
            if (!world_.try_get_raw(id, schema->id)) {
                std::vector<std::byte> zeros(schema->size);
                if (!world_.add_component_raw(id, schema->id, zeros)) {
                    error = "ComponentSetField: failed to add component";
                    return false;
                }
            }
            std::byte* raw = world_.try_get_mut_raw(id, schema->id);
            if (!raw) { error = "ComponentSetField: component raw pointer invalid"; return false; }
            const JsonValue* value = nullptr;
            if (args.is_object()) {
                if (const JsonValue* v = args.find("value")) value = v;
                else if (const JsonValue* v2 = args.find(cmd.field)) value = v2;
                else if (const JsonValue* v3 = args.find(field->name)) value = v3;
            }
            if (!value) value = &args;
            if (!write_field_value(raw, *field, *value)) {
                error = "ComponentSetField: invalid value";
                return false;
            }
            return true;
        }
        case CommandType::SelectionSet:
            return true;
        case CommandType::SceneLoad:
            error = "SceneLoad is not supported in this build";
            return false;
        case CommandType::PlayEnter:
        case CommandType::PlayExit:
        case CommandType::PlayPause:
        case CommandType::PlayStep:
        case CommandType::ScriptReload: {
            if (command_hook_) {
                if (command_hook_(cmd.type, cmd)) return true;
                error = "command failed: " + std::string(command_type_name(cmd.type));
                return false;
            }
            if (cmd.type == CommandType::PlayEnter) {
                if (!editor_.enter_play()) { error = "PlayEnter failed"; return false; }
                return true;
            }
            if (cmd.type == CommandType::PlayExit) {
                if (!editor_.exit_play_rollback()) { error = "PlayExit failed"; return false; }
                return true;
            }
            error = "unsupported command type in this build: " + std::string(command_type_name(cmd.type));
            return false;
        }
        case CommandType::Custom:
            error = "unsupported command type in this build: Custom";
            return false;
    }
    error = "unknown command";
    return false;
}

CommandBatchResult EditorCommandBus::dispatch(const EditorCommand& cmd) noexcept {
    CommandBatchResult result;
    if (in_transaction_) {
        std::string err;
        if (!execute_one(cmd, err)) {
            result.ok = false;
            result.error = std::move(err);
            return result;
        }
        ++txn_command_count_;
        result.applied = 1;
        return result;
    }

    const bool record = cmd.record_undo && is_undoable_command(cmd.type);
    SceneDocument before;
    std::vector<EntityId> before_ids;
    int32_t before_selection = -1;
    if (record) {
        before = editor_.capture_scene("History");
        before_ids = editor_.scene_entity_ids();
        before_selection = editor_.selected_scene_index();
    }

    std::string err;
    if (!execute_one(cmd, err)) {
        result.ok = false;
        result.error = std::move(err);
        return result;
    }
    result.applied = 1;

    if (record) {
        HistoryEntry entry;
        entry.label = cmd.label.empty() ? default_label(cmd) : cmd.label;
        entry.before = std::move(before);
        entry.before_ids = std::move(before_ids);
        entry.before_selection = before_selection;
        entry.after = editor_.capture_scene("History");
        entry.after_ids = editor_.scene_entity_ids();
        entry.after_selection = editor_.selected_scene_index();
        entry.merge_key = cmd.merge_key;
        entry.timestamp_ms = now_ms();
        push_history(std::move(entry), !cmd.merge_key.empty());
    }
    return result;
}

CommandBatchResult EditorCommandBus::dispatch_json(std::string_view json_array) noexcept {
    CommandBatchResult result;
    JsonValue root;
    JsonParser parser(json_array);
    if (!parser.parse(root)) {
        result.ok = false;
        result.error = "invalid command JSON";
        return result;
    }
    if (!root.is_array()) {
        result.ok = false;
        result.error = "command payload must be a JSON array";
        return result;
    }

    for (const JsonValue& item : root.array) {
        if (!item.is_object()) {
            result.ok = false;
            result.error = "command entry must be an object";
            return result;
        }
        const JsonValue* type_val = item.find("type");
        if (!type_val || !type_val->is_string()) {
            result.ok = false;
            result.error = "command entry missing string 'type'";
            return result;
        }
        EditorCommand cmd;
        if (!parse_command_type(type_val->str, cmd.type)) {
            result.ok = false;
            result.error = "unknown command type: " + type_val->str;
            return result;
        }
        if (const JsonValue* label = item.find("label")) {
            if (label->is_string()) cmd.label = label->str;
        }
        if (!parse_entity_ref(item.find("entity"), cmd.entity)) {
            result.ok = false;
            result.error = "invalid 'entity' reference";
            return result;
        }
        if (!parse_entity_ref(item.find("parent"), cmd.parent)) {
            result.ok = false;
            result.error = "invalid 'parent' reference";
            return result;
        }
        if (const JsonValue* component = item.find("component")) {
            if (!component->is_string()) {
                result.ok = false;
                result.error = "'component' must be string";
                return result;
            }
            cmd.component = component->str;
        }
        if (const JsonValue* field = item.find("field")) {
            if (!field->is_string()) {
                result.ok = false;
                result.error = "'field' must be string";
                return result;
            }
            cmd.field = field->str;
        }
        if (const JsonValue* module = item.find("module")) {
            if (!module->is_string()) {
                result.ok = false;
                result.error = "'module' must be string";
                return result;
            }
            cmd.module = module->str;
        }
        if (cmd.module.empty()) {
            if (const JsonValue* args_obj = item.find("jsonArgs")) {
                if (args_obj->is_object()) {
                    if (const JsonValue* module = args_obj->find("module")) {
                        if (module->is_string()) cmd.module = module->str;
                    }
                }
            }
        }
        if (const JsonValue* merge = item.find("mergeKey")) {
            if (merge->is_string()) cmd.merge_key = merge->str;
        }
        if (const JsonValue* record = item.find("recordUndo")) {
            if (record->is_bool()) cmd.record_undo = record->boolean;
        }
        if (const JsonValue* args = item.find("jsonArgs")) {
            cmd.json_args = serialize_json(*args);
        } else {
            // Support flat args keys on the command object for compact hand-authored payloads.
            JsonValue args_obj;
            args_obj.type = JsonValue::Type::Object;
            static constexpr const char* kMeta[] = {
                "type", "label", "entity", "parent", "component", "field", "mergeKey", "recordUndo"};
            for (const auto& kv : item.object) {
                bool is_meta = false;
                for (const char* m : kMeta) {
                    if (kv.first == m) { is_meta = true; break; }
                }
                if (!is_meta) args_obj.object.push_back(kv);
            }
            cmd.json_args = serialize_json(args_obj);
        }

        CommandBatchResult one = dispatch(cmd);
        if (!one.ok) {
            result.ok = false;
            result.error = std::move(one.error);
            return result;
        }
        ++result.applied;
    }
    return result;
}

} // namespace moonlite::editor
