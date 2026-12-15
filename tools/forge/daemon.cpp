#include "daemon.hpp"

#include "asset_database_service.hpp"
#include "asset_importer.hpp"
#include "scene_editor.hpp"

#include "moonlite/core/hash.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/script/luau_vm.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace moonlite::forge {

namespace {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Compact JSON DOM (same subset used by the editor command bus and DAP bridge)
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
            if (c != '\\') { out.push_back(c); continue; }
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
                default: return false;
            }
        }
        return false;
    }

    bool parse_array(JsonValue& out, int depth) noexcept {
        out.type = JsonValue::Type::Array;
        ++pos_;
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
        ++pos_;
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

bool get_string_member(const JsonValue& obj, std::string_view key, std::string& out) noexcept {
    const JsonValue* v = obj.find(key);
    if (!v || !v->is_string()) return false;
    out = v->str;
    return true;
}

bool get_number_member(const JsonValue& obj, std::string_view key, double& out) noexcept {
    const JsonValue* v = obj.find(key);
    if (!v || !v->is_number()) return false;
    out = v->number;
    return true;
}

// ---------------------------------------------------------------------------
// Misc helpers
// ---------------------------------------------------------------------------

std::string base64_encode(std::span<const std::byte> data) {
    static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t b0 = bytes[i];
        const uint32_t b1 = (i + 1 < data.size()) ? bytes[i + 1] : 0u;
        const uint32_t b2 = (i + 2 < data.size()) ? bytes[i + 2] : 0u;
        const uint32_t t = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(t >> 18) & 0x3F]);
        out.push_back(kTbl[(t >> 12) & 0x3F]);
        out.push_back((i + 1 < data.size()) ? kTbl[(t >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < data.size()) ? kTbl[t & 0x3F] : '=');
    }
    return out;
}

bool read_file_bytes(const fs::path& path, std::vector<std::byte>& out) noexcept {
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::rewind(f);
    if (sz < 0) { std::fclose(f); return false; }
    out.resize(static_cast<size_t>(sz));
    const bool ok = sz == 0 || std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

bool write_file_bytes(const fs::path& path, std::span<const std::byte> data) noexcept {
    std::error_code ec;
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path(), ec);
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

std::string quote_arg(std::string_view arg) {
#ifdef _WIN32
    std::string out = "\"";
    for (char c : arg) {
        if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char c : arg) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out += "'";
    return out;
#endif
}

const char* shader_entry_for(std::string_view stem) noexcept {
    if (stem == "gpu_cull" || stem == "cluster_light" || stem == "hiz_downsample" ||
        stem == "gpu_particles_sim" || stem == "gpu_swarm_sim" || stem == "gpu_bullets_sim" ||
        stem == "gpu_foliage_cull" || stem == "gpu_cloth_sim") {
        return "cs_main";
    }
    if (stem == "depth_prepass") return "vs_main";
    return nullptr;
}

std::string slangc_path() {
    if (const char* env = std::getenv("MOONLITE_SLANGC")) {
        if (*env) return env;
    }
    return "slangc";
}

bool compile_slang_to_wgsl(const fs::path& src, std::string& out_wgsl, std::string& out_error) {
    static std::atomic<uint64_t> counter{1};
    const std::string stem = src.stem().string();
    const auto tmp = fs::temp_directory_path() /
                     ("moonlite_daemon_" + stem + "_" + std::to_string(counter.fetch_add(1)) + ".wgsl");
    std::string cmd = quote_arg(slangc_path()) + " " + quote_arg(src.string()) +
                      " -target wgsl -matrix-layout-column-major";
    if (const char* entry = shader_entry_for(stem)) {
        cmd += " -entry ";
        cmd += entry;
    }
    cmd += " -o " + quote_arg(tmp.string());
#ifdef _WIN32
    cmd += " > NUL 2>&1";
#else
    cmd += " > /dev/null 2>&1";
#endif
    const int rc = std::system(cmd.c_str());
    if (rc != 0) {
        out_error = "slangc failed (exit " + std::to_string(rc) + ")";
        return false;
    }
    std::vector<std::byte> bytes;
    std::error_code ec;
    const bool ok = read_file_bytes(tmp, bytes);
    fs::remove(tmp, ec);
    if (!ok || bytes.empty()) {
        out_error = "slangc produced no WGSL output";
        return false;
    }
    out_wgsl.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return true;
}

struct WatchFileState {
    fs::file_time_type mtime{};
    bool has_mtime{false};
};

std::map<std::string, fs::file_time_type> scan_watch_files(
    const fs::path& root, const std::vector<std::string>& patterns) {
    std::map<std::string, fs::file_time_type> result;
    std::error_code ec;
    if (!fs::exists(root, ec)) return result;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string ext = it->path().extension().string();
        if (!patterns.empty() &&
            std::find(patterns.begin(), patterns.end(), ext) == patterns.end()) {
            continue;
        }
        result.emplace(it->path().lexically_normal().string(), it->last_write_time(ec));
    }
    return result;
}

} // namespace

struct DaemonServer::WatcherState {
    uint32_t id{0};
    fs::path root;
    std::vector<std::string> patterns;
    std::atomic<bool> stop{false};
    std::thread thread;
};

DaemonServer::DaemonServer(std::string default_workspace)
    : default_workspace_(std::move(default_workspace)) {}

DaemonServer::~DaemonServer() {
    std::vector<std::shared_ptr<WatcherState>> states;
    {
        std::lock_guard lock(watchers_mutex_);
        for (auto& kv : watchers_) {
            kv.second->stop.store(true, std::memory_order_release);
            states.push_back(kv.second);
        }
        watchers_.clear();
    }
    for (auto& s : states) {
        if (s->thread.joinable()) s->thread.join();
    }
}

void DaemonServer::set_notification_callback(NotificationFn cb) {
    std::lock_guard lock(notify_mutex_);
    notification_cb_ = std::move(cb);
}

std::vector<std::string> DaemonServer::drain_notifications() {
    std::lock_guard lock(notify_mutex_);
    std::vector<std::string> out;
    out.swap(notifications_);
    return out;
}

void DaemonServer::emit_notification(std::string json) {
    NotificationFn cb;
    {
        std::lock_guard lock(notify_mutex_);
        cb = notification_cb_;
        if (!cb) notifications_.push_back(json);
    }
    if (cb) cb(json);
}

std::string DaemonServer::frame(std::string_view json_body) {
    return "Content-Length: " + std::to_string(json_body.size()) + "\r\n\r\n" +
           std::string(json_body);
}

bool DaemonServer::unframe_one(std::string_view input, size_t& consumed, std::string& body) {
    consumed = 0;
    body.clear();
    size_t header_end = input.find("\r\n\r\n");
    size_t sep_len = 4;
    if (header_end == std::string_view::npos) {
        header_end = input.find("\n\n");
        sep_len = 2;
    }
    if (header_end == std::string_view::npos) return false;

    size_t content_length = 0;
    bool have_length = false;
    size_t pos = 0;
    while (pos < header_end) {
        size_t eol = input.find('\n', pos);
        if (eol == std::string_view::npos || eol > header_end) eol = header_end;
        std::string_view line = input.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        constexpr std::string_view kPrefix = "Content-Length:";
        if (line.size() >= kPrefix.size()) {
            bool match = true;
            for (size_t i = 0; i < kPrefix.size(); ++i) {
                const char a = line[i];
                const char b = kPrefix[i];
                const char la = (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a') : a;
                const char lb = (b >= 'A' && b <= 'Z') ? static_cast<char>(b - 'A' + 'a') : b;
                if (la != lb) { match = false; break; }
            }
            if (match) {
                size_t vpos = kPrefix.size();
                while (vpos < line.size() && (line[vpos] == ' ' || line[vpos] == '\t')) ++vpos;
                size_t v = 0;
                bool any = false;
                while (vpos < line.size() && line[vpos] >= '0' && line[vpos] <= '9') {
                    v = v * 10 + static_cast<size_t>(line[vpos] - '0');
                    ++vpos;
                    any = true;
                }
                if (any) {
                    content_length = v;
                    have_length = true;
                }
            }
        }
        pos = eol + 1;
    }
    if (!have_length || content_length > (64ULL * 1024ULL * 1024ULL)) return false;
    const size_t body_start = header_end + sep_len;
    if (input.size() < body_start + content_length) return false;
    body.assign(input.substr(body_start, content_length));
    consumed = body_start + content_length;
    return true;
}

std::string DaemonServer::start_watch(const std::string& root_in, std::vector<std::string> patterns) {
    std::string root_text = root_in.empty() ? default_workspace_ : root_in;
    if (root_text.empty()) root_text = ".";
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(fs::path(root_text), ec);
    if (ec || !fs::exists(root, ec) || !fs::is_directory(root, ec)) {
        return {};
    }
    if (patterns.empty()) {
        patterns = {".luau", ".scene", ".prefab", ".mat", ".slang", ".gltf", ".glb", ".png"};
    }
    auto state = std::make_shared<WatcherState>();
    state->id = next_watch_id_.fetch_add(1);
    state->root = root;
    state->patterns = patterns;

    auto mtimes = std::make_shared<std::map<std::string, fs::file_time_type>>(
        scan_watch_files(root, patterns));

    state->thread = std::thread([this, state, mtimes]() {
        while (!state->stop.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            if (state->stop.load(std::memory_order_acquire)) break;
            auto current = scan_watch_files(state->root, state->patterns);
            for (const auto& kv : current) {
                auto prev = mtimes->find(kv.first);
                if (prev != mtimes->end() && prev->second == kv.second) continue;
                (*mtimes)[kv.first] = kv.second;

                const fs::path path(kv.first);
                const std::string ext = path.extension().string();
                std::string kind;
                std::string payload_b64;
                std::string error_text;
                if (ext == ".luau") {
                    kind = "script";
                    std::vector<std::byte> bytes;
                    if (read_file_bytes(path, bytes)) {
                        auto compiled = script::LuauVm::compile_source(
                            std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), 1);
                        if (compiled) payload_b64 = base64_encode(*compiled);
                        else error_text = "luau compile failed";
                    } else {
                        error_text = "failed to read script";
                    }
                } else if (ext == ".slang") {
                    kind = "shader";
                    std::string wgsl;
                    if (compile_slang_to_wgsl(path, wgsl, error_text)) {
                        payload_b64 = base64_encode(
                            std::as_bytes(std::span<const char>(wgsl.data(), wgsl.size())));
                    }
                } else if (ext == ".scene" || ext == ".prefab") {
                    kind = "scene";
                    std::vector<std::byte> bytes;
                    if (read_file_bytes(path, bytes)) payload_b64 = base64_encode(bytes);
                } else if (ext == ".mat") {
                    kind = "material";
                    std::vector<std::byte> bytes;
                    if (read_file_bytes(path, bytes)) payload_b64 = base64_encode(bytes);
                } else {
                    kind = "asset";
                }

                std::error_code rel_ec;
                std::string rel = fs::relative(path, state->root, rel_ec).generic_string();
                if (rel_ec || rel.empty()) rel = path.filename().string();
                std::string params = "{\"watchId\":" + std::to_string(state->id) + ",\"path\":";
                append_json_string(params, rel);
                params += ",\"kind\":";
                append_json_string(params, kind);
                if (!payload_b64.empty()) {
                    params += ",\"payloadBase64\":";
                    append_json_string(params, payload_b64);
                }
                if (!error_text.empty()) {
                    params += ",\"error\":";
                    append_json_string(params, error_text);
                }
                params += "}";
                std::string notif = "{\"jsonrpc\":\"2.0\",\"method\":\"watch.changed\",\"params\":";
                notif += params;
                notif += "}";
                emit_notification(std::move(notif));
            }
        }
    });

    {
        std::lock_guard lock(watchers_mutex_);
        watchers_[state->id] = state;
    }
    return "{\"watchId\":" + std::to_string(state->id) + "}";
}

bool DaemonServer::stop_watch(uint32_t watch_id) {
    std::shared_ptr<WatcherState> state;
    {
        std::lock_guard lock(watchers_mutex_);
        auto it = watchers_.find(watch_id);
        if (it == watchers_.end()) return false;
        state = it->second;
        watchers_.erase(it);
    }
    state->stop.store(true, std::memory_order_release);
    if (state->thread.joinable()) state->thread.join();
    return true;
}

std::string DaemonServer::handle_json(std::string_view json) {
    JsonValue root;
    JsonParser parser(json);
    if (!parser.parse(root) || !root.is_object()) {
        return "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"parse error\"}}";
    }
    const JsonValue* method_val = root.find("method");
    if (!method_val || !method_val->is_string()) {
        return "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,\"message\":\"invalid request\"}}";
    }
    const JsonValue* id_val = root.find("id");
    const bool has_id = id_val != nullptr;
    const std::string id_json = id_val ? serialize_json(*id_val) : "null";
    const JsonValue* params_ptr = root.find("params");
    JsonValue null_params;
    null_params.type = JsonValue::Type::Object;
    const JsonValue& params = params_ptr ? *params_ptr : null_params;
    const std::string_view method = method_val->str;

    auto error_response = [&](int code, std::string_view message) {
        if (!has_id) return std::string();
        std::string out = "{\"jsonrpc\":\"2.0\",\"id\":";
        out += id_json;
        out += ",\"error\":{\"code\":";
        out += std::to_string(code);
        out += ",\"message\":";
        append_json_string(out, message);
        out += "}}";
        return out;
    };
    auto ok_response = [&](std::string_view result_json) {
        if (!has_id) return std::string();
        std::string out = "{\"jsonrpc\":\"2.0\",\"id\":";
        out += id_json;
        out += ",\"result\":";
        out += result_json;
        out += "}";
        return out;
    };
    auto require_object_params = [&]() -> bool { return params.is_object(); };

    if (method == "daemon.hello") {
        return ok_response(
            "{\"protocolVersion\":1,\"engineVersion\":\"0.1.0\",\"capabilities\":["
            "\"watch\",\"shader.compile\",\"script.compile\",\"asset.importGltf\","
            "\"asset.importTexture\",\"asset.scan\","
            "\"types.generate\",\"publish.bundle\"]}");
    }

    if (method == "daemon.shutdown") {
        shutdown_.store(true, std::memory_order_release);
        return ok_response("{}");
    }

    if (method == "types.generate") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string out_path;
        (void)get_string_member(params, "outPath", out_path);
        const std::string dts = script::LuauVm::generate_d_luau();
        if (!out_path.empty()) {
            if (!write_file_bytes(fs::path(out_path),
                                  std::as_bytes(std::span{dts.data(), dts.size()}))) {
                return error_response(-32002, "failed to write types file");
            }
        }
        std::string res = "{\"bytes\":" + std::to_string(dts.size()) + ",\"outPath\":";
        append_json_string(res, out_path);
        res += "}";
        return ok_response(res);
    }

    if (method == "shader.compile") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string source_path;
        if (!get_string_member(params, "sourcePath", source_path) || source_path.empty()) {
            return error_response(-32001, "sourcePath required");
        }
        std::error_code ec;
        if (!fs::exists(source_path, ec)) return error_response(-32002, "source file not found");
        const auto t0 = std::chrono::steady_clock::now();
        std::string wgsl;
        std::string err;
        if (!compile_slang_to_wgsl(fs::path(source_path), wgsl, err)) {
            return error_response(-32003, err);
        }
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
        std::string res = "{\"wgsl\":";
        append_json_string(res, wgsl);
        res += ",\"durationMs\":";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.3f", ms);
        res += buf;
        res += "}";
        return ok_response(res);
    }

    if (method == "script.compile") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string path;
        std::string source;
        double optimize = 1.0;
        if (get_string_member(params, "path", path) && !path.empty()) {
            std::vector<std::byte> bytes;
            if (!read_file_bytes(fs::path(path), bytes)) {
                return error_response(-32002, "script file not found");
            }
            source.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        } else if (!get_string_member(params, "source", source)) {
            return error_response(-32001, "path or source required");
        }
        (void)get_number_member(params, "optimize", optimize);
        auto compiled = script::LuauVm::compile_source(source, static_cast<int>(optimize));
        if (!compiled) {
            std::string msg(compiled.error().message);
            std::string out = "{\"jsonrpc\":\"2.0\",\"id\":";
            out += id_json;
            out += ",\"error\":{\"code\":-32003,\"message\":";
            append_json_string(out, msg.empty() ? "luau compile failed" : msg);
            out += "}}";
            return has_id ? out : std::string();
        }
        std::string res = "{\"bytecodeBase64\":";
        append_json_string(res, base64_encode(*compiled));
        res += "}";
        return ok_response(res);
    }

    if (method == "asset.importGltf") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string input_path;
        std::string out_dir;
        std::string compression_text = "none";
        if (!get_string_member(params, "inputPath", input_path) || input_path.empty() ||
            !get_string_member(params, "outDir", out_dir) || out_dir.empty()) {
            return error_response(-32001, "inputPath and outDir required");
        }
        (void)get_string_member(params, "compression", compression_text);
        auto compression = render::Ktx2Compression::None;
        if (compression_text == "bc7") compression = render::Ktx2Compression::BC7;
        else if (compression_text == "astc") compression = render::Ktx2Compression::ASTC4x4;
        else if (compression_text != "none") return error_response(-32001, "invalid compression");
        AssetDatabase db(default_workspace_.empty() ? out_dir : default_workspace_);
        auto imported = db.import_gltf(fs::path(input_path), fs::path(out_dir), compression);
        if (!imported) {
            std::string msg(imported.error().message);
            return error_response(-32003, msg.empty() ? "glTF import failed" : msg);
        }
        // Reuse the importer summary counters while exposing the new .meta/GUID outputs.
        uint32_t meshes = 0, anims = 0, textures = 0, materials = 0;
        for (const auto& asset : *imported) {
            if (asset.path.size() >= 5 && asset.path.compare(asset.path.size() - 5, 5, ".mesh") == 0) ++meshes;
            else if (asset.path.size() >= 5 && asset.path.compare(asset.path.size() - 5, 5, ".anim") == 0) ++anims;
            else if (asset.path.size() >= 5 && asset.path.compare(asset.path.size() - 5, 5, ".ktx2") == 0) ++textures;
            else if (asset.path.size() >= 4 && asset.path.compare(asset.path.size() - 4, 4, ".mat") == 0) ++materials;
        }
        std::string res = "{\"meshes\":" + std::to_string(meshes) +
                          ",\"animations\":" + std::to_string(anims) +
                          ",\"textures\":" + std::to_string(textures) +
                          ",\"materials\":" + std::to_string(materials) +
                          ",\"outputFiles\":[";
        for (size_t i = 0; i < imported->size(); ++i) {
            if (i > 0) res.push_back(',');
            append_json_string(res, (*imported)[i].path);
        }
        res += "],\"assets\":[";
        for (size_t i = 0; i < imported->size(); ++i) {
            if (i > 0) res.push_back(',');
            const auto& asset = (*imported)[i];
            res += "{\"path\":";
            append_json_string(res, asset.path);
            res += ",\"guid\":";
            append_json_string(res, asset.guid);
            res += ",\"thumbnail\":";
            append_json_string(res, asset.thumbnail);
            res += "}";
        }
        res += "]}";
        return ok_response(res);
    }

    if (method == "asset.importTexture") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string input_path;
        std::string out_dir;
        std::string compression_text = "none";
        if (!get_string_member(params, "inputPath", input_path) || input_path.empty() ||
            !get_string_member(params, "outDir", out_dir) || out_dir.empty()) {
            return error_response(-32001, "inputPath and outDir required");
        }
        (void)get_string_member(params, "compression", compression_text);
        auto compression = render::Ktx2Compression::None;
        if (compression_text == "bc7") compression = render::Ktx2Compression::BC7;
        else if (compression_text == "astc") compression = render::Ktx2Compression::ASTC4x4;
        else if (compression_text != "none") return error_response(-32001, "invalid compression");
        AssetDatabase db(default_workspace_.empty() ? out_dir : default_workspace_);
        auto imported = db.import_texture(fs::path(input_path), fs::path(out_dir), compression);
        if (!imported) {
            std::string msg(imported.error().message);
            return error_response(-32003, msg.empty() ? "texture import failed" : msg);
        }
        std::string res = "{\"path\":";
        append_json_string(res, imported->path);
        res += ",\"ktx2Path\":";
        append_json_string(res, imported->path);
        res += ",\"guid\":";
        append_json_string(res, imported->guid);
        res += ",\"blake3\":";
        append_json_string(res, imported->blake3);
        res += ",\"thumbnail\":";
        append_json_string(res, imported->thumbnail);
        res += "}";
        return ok_response(res);
    }

    if (method == "asset.scan") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string root_path;
        (void)get_string_member(params, "root", root_path);
        if (root_path.empty()) root_path = default_workspace_;
        if (root_path.empty()) return error_response(-32001, "root or daemon workspace required");
        AssetDatabase db(root_path);
        auto stats = db.scan();
        std::string res = "{\"total\":" + std::to_string(stats.total) +
                          ",\"createdMeta\":" + std::to_string(stats.created_meta) +
                          ",\"updatedMeta\":" + std::to_string(stats.updated_meta) +
                          ",\"changedGuids\":[";
        for (size_t i = 0; i < stats.changed_guids.size(); ++i) {
            if (i > 0) res.push_back(',');
            append_json_string(res, stats.changed_guids[i]);
        }
        res += "],\"assets\":[";
        std::vector<std::pair<std::string, const moonlite::asset::AssetRecord*>> listed;
        listed.reserve(db.records().size());
        for (const auto& [guid, rec] : db.records()) {
            listed.emplace_back(guid, &rec);
        }
        std::sort(listed.begin(), listed.end(), [&](const auto& a, const auto& b) {
            return db.path_for_guid(a.first) < db.path_for_guid(b.first);
        });
        for (size_t i = 0; i < listed.size(); ++i) {
            if (i > 0) res.push_back(',');
            const auto& rec = *listed[i].second;
            res += "{\"guid\":";
            append_json_string(res, listed[i].first);
            res += ",\"path\":";
            append_json_string(res, db.path_for_guid(listed[i].first));
            res += ",\"type\":";
            append_json_string(res, rec.type);
            res += ",\"blake3\":";
            append_json_string(res, rec.blake3);
            res += ",\"thumbnail\":";
            append_json_string(res, rec.thumbnail);
            res += "}";
        }
        res += "]}";
        return ok_response(res);
    }

    if (method == "publish.bundle") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string project_dir;
        std::string out_dir;
        std::string entry = "main";
        if (!get_string_member(params, "projectDir", project_dir) || project_dir.empty() ||
            !get_string_member(params, "outDir", out_dir) || out_dir.empty()) {
            return error_response(-32001, "projectDir and outDir required");
        }
        (void)get_string_member(params, "entry", entry);
        auto result = publish_gpak_bundle(project_dir, out_dir, entry);
        if (!result) {
            return error_response(-32003, "publish failed");
        }
        std::string res = "{\"gpakPath\":";
        append_json_string(res, result->gpak_path);
        res += ",\"manifestPath\":";
        append_json_string(res, result->manifest_path);
        res += ",\"gpakChunks\":" + std::to_string(result->gpak_chunks) +
               ",\"fastcdcChunks\":" + std::to_string(result->fastcdc_chunks) +
               ",\"totalBytes\":" + std::to_string(result->total_bytes) +
               ",\"blake3\":";
        append_json_string(res, hash_to_hex(result->gpak_blake3));
        res += ",\"integrity\":";
        append_json_string(res, result->integrity);
        res += "}";
        return ok_response(res);
    }

    if (method == "watch.start") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        std::string root;
        (void)get_string_member(params, "root", root);
        std::vector<std::string> patterns;
        if (const JsonValue* pats = params.find("patterns")) {
            if (pats->is_array()) {
                for (const auto& p : pats->array) {
                    if (p.is_string()) patterns.push_back(p.str);
                }
            }
        }
        std::string result = start_watch(root, patterns);
        if (result.empty()) return error_response(-32002, "workspace root not found");
        return ok_response(result);
    }

    if (method == "watch.stop") {
        if (!require_object_params()) return error_response(-32001, "params must be object");
        double watch_id = 0.0;
        if (!get_number_member(params, "watchId", watch_id) || watch_id <= 0.0) {
            return error_response(-32001, "watchId required");
        }
        if (!stop_watch(static_cast<uint32_t>(watch_id))) {
            return error_response(-32001, "unknown watchId");
        }
        return ok_response("{}");
    }

    return error_response(-32601, "method not found");
}

int run_stdio_daemon(std::string default_workspace) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    DaemonServer server(default_workspace);
    std::mutex write_mutex;
    server.set_notification_callback([&](std::string_view json) {
        const std::string framed = DaemonServer::frame(json);
        std::lock_guard lock(write_mutex);
        std::fwrite(framed.data(), 1, framed.size(), stdout);
        std::fflush(stdout);
    });

    while (!server.shutdown_requested()) {
        std::string body;
        bool have = false;
        size_t content_length = 0;
        bool have_length = false;
        std::string line;
        while (true) {
            const int c = std::fgetc(stdin);
            if (c == EOF) return 0;
            if (c == '\n') {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) {
                    if (have_length) { have = true; break; }
                    continue;
                }
                constexpr std::string_view kPrefix = "Content-Length:";
                if (line.size() >= kPrefix.size()) {
                    bool match = true;
                    for (size_t i = 0; i < kPrefix.size(); ++i) {
                        char a = line[i];
                        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                        char b = kPrefix[i];
                        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                        if (a != b) { match = false; break; }
                    }
                    if (match) {
                        content_length = std::strtoul(line.c_str() + kPrefix.size(), nullptr, 10);
                        have_length = true;
                    }
                }
                line.clear();
                continue;
            }
            line.push_back(static_cast<char>(c));
            if (line.size() > 4096 && !have_length) return 0;
        }
        if (!have || content_length > 64ULL * 1024ULL * 1024ULL) return 0;
        body.resize(content_length);
        if (content_length > 0 &&
            std::fread(body.data(), 1, content_length, stdin) != content_length) {
            return 0;
        }
        const std::string response = server.handle_json(body);
        if (!response.empty()) {
            const std::string framed = DaemonServer::frame(response);
            std::lock_guard lock(write_mutex);
            std::fwrite(framed.data(), 1, framed.size(), stdout);
            std::fflush(stdout);
        }
    }
    return 0;
}

} // namespace moonlite::forge
