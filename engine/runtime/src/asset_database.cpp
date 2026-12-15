#include "moonlite/runtime/asset_database.hpp"

#include "moonlite/core/hash.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace moonlite::asset {

namespace {

struct JValue {
    enum class Type : uint8_t { Null = 0, Bool, Number, String, Array, Object };
    Type type{Type::Null};
    bool boolean{false};
    double number{0.0};
    std::string str;
    std::vector<JValue> array;
    std::vector<std::pair<std::string, JValue>> object;

    const JValue* find(std::string_view key) const noexcept {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : object) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) noexcept : s_(input) {}

    bool parse(JValue& out) noexcept {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == s_.size();
    }

private:
    void skip_ws() noexcept {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
            else break;
        }
    }

    bool parse_value(JValue& out, int depth) noexcept {
        if (depth > 32 || pos_ >= s_.size()) return false;
        skip_ws();
        if (pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            out.type = JValue::Type::String;
            return parse_string(out.str);
        }
        if (c == 't') {
            if (s_.substr(pos_, 4) != "true") return false;
            pos_ += 4;
            out.type = JValue::Type::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f') {
            if (s_.substr(pos_, 5) != "false") return false;
            pos_ += 5;
            out.type = JValue::Type::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n') {
            if (s_.substr(pos_, 4) != "null") return false;
            pos_ += 4;
            out.type = JValue::Type::Null;
            return true;
        }
        return parse_number(out);
    }

    bool parse_object(JValue& out, int depth) noexcept {
        out.type = JValue::Type::Object;
        ++pos_;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            JValue val;
            if (!parse_value(val, depth)) return false;
            out.object.emplace_back(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_array(JValue& out, int depth) noexcept {
        out.type = JValue::Type::Array;
        ++pos_;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            JValue val;
            if (!parse_value(val, depth)) return false;
            out.array.push_back(std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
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
            const char e = s_[pos_++];
            switch (e) {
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
                    unsigned cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = s_[pos_++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
                        else return false;
                    }
                    if (cp < 0x80) out.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: out.push_back(e); break;
            }
        }
        return false;
    }

    bool parse_number(JValue& out) noexcept {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ == start) return false;
        const std::string num(s_.substr(start, pos_ - start));
        char* endp = nullptr;
        out.type = JValue::Type::Number;
        out.number = std::strtod(num.c_str(), &endp);
        return endp && *endp == '\0';
    }

    std::string_view s_;
    size_t pos_{0};
};

void append_json_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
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
    out.push_back('"');
}

bool is_hex_lower(std::string_view s, size_t expected) noexcept {
    if (s.size() != expected) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

} // namespace

bool is_valid_asset_guid(std::string_view hex) noexcept {
    return is_hex_lower(hex, kAssetGuidHexLength);
}

bool AssetGuid::valid() const noexcept {
    return is_valid_asset_guid(hex);
}

AssetGuid AssetGuid::generate(std::string_view seed) noexcept {
    static uint64_t counter = 0;
    const uint64_t t = static_cast<uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    char buf[128];
    const int n = std::snprintf(buf, sizeof(buf), "%.*s|%llu|%llu",
                                static_cast<int>(seed.size()), seed.data(),
                                static_cast<unsigned long long>(t),
                                static_cast<unsigned long long>(++counter));
    AssetGuid out;
    const std::string full = hash_to_hex(
        blake3_256(std::string_view(buf, n > 0 ? static_cast<size_t>(n) : 0)));
    out.hex = full.substr(0, kAssetGuidHexLength);
    return out;
}

AssetGuid AssetGuid::from_path(std::string_view path) noexcept {
    const std::string full = hash_to_hex(blake3_256(path));
    AssetGuid out;
    out.hex = full.substr(0, kAssetGuidHexLength);
    return out;
}

std::string asset_type_from_path(std::string_view path) noexcept {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos) return "asset";
    std::string ext(path.substr(dot));
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    if (ext == ".mesh") return "mesh";
    if (ext == ".anim") return "animation";
    if (ext == ".ktx2") return "texture.ktx2";
    if (ext == ".mat") return "material";
    if (ext == ".scene") return "scene";
    if (ext == ".prefab") return "prefab";
    if (ext == ".gltf" || ext == ".glb") return "model.gltf";
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") return "texture.image";
    if (ext == ".wav" || ext == ".ogg" || ext == ".mp3") return "audio";
    if (ext == ".luau") return "script.luau";
    if (ext == ".ttf" || ext == ".otf") return "font";
    return "asset";
}

std::string asset_blake3_hex(std::span<const std::byte> data) noexcept {
    return hash_to_hex(blake3_256(data));
}

std::string asset_blake3_hex(std::string_view text) noexcept {
    return hash_to_hex(blake3_256(text));
}

std::string meta_path_for(std::string_view asset_path) {
    std::string out(asset_path);
    out += ".meta";
    return out;
}

std::string thumbnail_vfs_path(std::string_view guid) noexcept {
    return ".moonlite/thumbs/" + std::string(guid) + ".png";
}

std::string AssetRecord::serialize_json() const {
    std::string out;
    out.reserve(512);
    out += "{\n";
    out += "  \"formatVersion\": " + std::to_string(format_version) + ",\n";
    out += "  \"guid\": ";
    append_json_string(out, guid);
    out += ",\n  \"type\": ";
    append_json_string(out, type);
    out += ",\n  \"blake3\": ";
    append_json_string(out, blake3);
    out += ",\n  \"source\": ";
    append_json_string(out, source);
    out += ",\n  \"dependencies\": [";
    for (size_t i = 0; i < dependencies.size(); ++i) {
        if (i > 0) out += ", ";
        append_json_string(out, dependencies[i]);
    }
    out += "],\n  \"importer\": ";
    append_json_string(out, importer);
    out += ",\n  \"importerVersion\": ";
    append_json_string(out, importer_version);
    out += ",\n  \"importSettings\": {\n    \"compression\": ";
    append_json_string(out, import_compression);
    out += ",\n    \"generateMips\": ";
    out += import_generate_mips ? "true" : "false";
    out += ",\n    \"oriented\": ";
    append_json_string(out, import_oriented);
    out += "\n  },\n  \"thumbnail\": ";
    append_json_string(out, thumbnail);
    out += "\n}\n";
    return out;
}

Result<AssetRecord> AssetRecord::parse_json(std::string_view json) noexcept {
    JValue root;
    JsonParser parser(json);
    if (!parser.parse(root) || root.type != JValue::Type::Object) {
        return make_error(ErrorCode::InvalidFormat, "invalid asset meta JSON");
    }
    AssetRecord rec;
    if (const JValue* v = root.find("formatVersion"); v && v->type == JValue::Type::Number) {
        rec.format_version = static_cast<uint32_t>(std::max(0.0, v->number));
    }
    auto read_str = [&](std::string_view key, std::string& out) {
        if (const JValue* v = root.find(key); v && v->type == JValue::Type::String) out = v->str;
    };
    read_str("guid", rec.guid);
    read_str("type", rec.type);
    read_str("blake3", rec.blake3);
    read_str("source", rec.source);
    read_str("importer", rec.importer);
    read_str("importerVersion", rec.importer_version);
    read_str("thumbnail", rec.thumbnail);
    if (const JValue* deps = root.find("dependencies"); deps && deps->type == JValue::Type::Array) {
        rec.dependencies.clear();
        for (const auto& dep : deps->array) {
            if (dep.type == JValue::Type::String) rec.dependencies.push_back(dep.str);
        }
    }
    if (const JValue* settings = root.find("importSettings");
        settings && settings->type == JValue::Type::Object) {
        if (const JValue* c = settings->find("compression"); c && c->type == JValue::Type::String) {
            rec.import_compression = c->str;
        }
        if (const JValue* m = settings->find("generateMips"); m && m->type == JValue::Type::Bool) {
            rec.import_generate_mips = m->boolean;
        }
        if (const JValue* o = settings->find("oriented"); o && o->type == JValue::Type::String) {
            rec.import_oriented = o->str;
        }
    }
    if (!is_valid_asset_guid(rec.guid)) {
        return make_error(ErrorCode::InvalidFormat, "asset meta missing valid guid");
    }
    return rec;
}

} // namespace moonlite::asset
