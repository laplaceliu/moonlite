#include "moonlite/platform/host_protocol.hpp"

#include <cstdlib>

namespace moonlite::platform {

namespace {

std::string json_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string quoted(std::string_view s) {
    std::string out = "\"";
    out += json_escape(s);
    out += "\"";
    return out;
}

void skip_ws(std::string_view s, size_t& p) noexcept {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
}

bool parse_json_string(std::string_view s, size_t& p, std::string& out) {
    if (p >= s.size() || s[p] != '"') return false;
    ++p;
    out.clear();
    while (p < s.size()) {
        const char c = s[p++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (p >= s.size()) return false;
        const char e = s[p++];
        switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            default: out.push_back(e); break;
        }
    }
    return false;
}

// Extract a top-level object member's raw JSON value (object, array, string, number, bool).
bool find_member(std::string_view json, std::string_view key, std::string& raw) {
    size_t p = 0;
    skip_ws(json, p);
    if (p >= json.size() || json[p] != '{') return false;
    ++p;
    while (p < json.size()) {
        skip_ws(json, p);
        if (p >= json.size() || json[p] == '}') return false;
        std::string member;
        if (!parse_json_string(json, p, member)) return false;
        skip_ws(json, p);
        if (p >= json.size() || json[p] != ':') return false;
        ++p;
        skip_ws(json, p);
        const size_t start = p;
        if (p >= json.size()) return false;
        if (json[p] == '"') {
            std::string ignored;
            if (!parse_json_string(json, p, ignored)) return false;
        } else if (json[p] == '{' || json[p] == '[') {
            const char open = json[p];
            const char close = open == '{' ? '}' : ']';
            int depth = 0;
            while (p < json.size()) {
                const char c = json[p++];
                if (c == '"') {
                    std::string ignored;
                    --p;
                    if (!parse_json_string(json, p, ignored)) return false;
                    continue;
                }
                if (c == open) ++depth;
                else if (c == close) {
                    --depth;
                    if (depth == 0) break;
                }
            }
        } else {
            while (p < json.size() && json[p] != ',' && json[p] != '}' && json[p] != ' ' &&
                   json[p] != '\r' && json[p] != '\n' && json[p] != '\t') {
                ++p;
            }
        }
        if (member == key) {
            raw.assign(json.substr(start, p - start));
            return true;
        }
        skip_ws(json, p);
        if (p < json.size() && json[p] == ',') ++p;
    }
    return false;
}

bool get_string_field(std::string_view json, std::string_view key, std::string& out) {
    std::string raw;
    if (!find_member(json, key, raw) || raw.size() < 2 || raw.front() != '"') return false;
    size_t p = 0;
    return parse_json_string(raw, p, out);
}

bool get_u32_field(std::string_view json, std::string_view key, uint32_t& out) {
    std::string raw;
    if (!find_member(json, key, raw) || raw.empty()) return false;
    out = static_cast<uint32_t>(std::strtoul(raw.c_str(), nullptr, 10));
    return true;
}

bool get_bool_field(std::string_view json, std::string_view key, bool& out) {
    std::string raw;
    if (!find_member(json, key, raw)) return false;
    if (raw == "true") { out = true; return true; }
    if (raw == "false") { out = false; return true; }
    return false;
}

} // namespace

std::string HostProtocolV1::make_hello(std::string_view app_id, std::string_view session_id,
                                       std::string_view engine_version) {
    std::string params = "{\"app\":" + quoted(app_id) +
                         ",\"session\":" + quoted(session_id) +
                         ",\"engine\":" + quoted(engine_version) +
                         ",\"protocol\":" + std::to_string(kVersion) +
                         ",\"capabilities\":" + std::string(kCapabilitiesJson) + "}";
    return make_event("host.hello", params, app_id);
}

std::string HostProtocolV1::make_request(uint32_t id, std::string_view method,
                                         std::string_view params_json,
                                         std::string_view app_id) {
    std::string out = "{\"protocol\":" + quoted(kProtocolName) +
                      ",\"version\":" + std::to_string(kVersion) +
                      ",\"id\":" + std::to_string(id) +
                      ",\"type\":\"request\",\"method\":" + quoted(method) +
                      ",\"params\":";
    out += params_json.empty() ? "{}" : std::string(params_json);
    if (!app_id.empty()) out += ",\"app\":" + quoted(app_id);
    out += "}";
    return out;
}

std::string HostProtocolV1::make_event(std::string_view method, std::string_view params_json,
                                       std::string_view app_id) {
    std::string out = "{\"protocol\":" + quoted(kProtocolName) +
                      ",\"version\":" + std::to_string(kVersion) +
                      ",\"type\":\"event\",\"method\":" + quoted(method) +
                      ",\"params\":";
    out += params_json.empty() ? "{}" : std::string(params_json);
    if (!app_id.empty()) out += ",\"app\":" + quoted(app_id);
    out += "}";
    return out;
}

std::string HostProtocolV1::make_response(uint32_t id, bool ok,
                                          std::string_view result_json,
                                          std::string_view error) {
    std::string out = "{\"protocol\":" + quoted(kProtocolName) +
                      ",\"version\":" + std::to_string(kVersion) +
                      ",\"id\":" + std::to_string(id) +
                      ",\"type\":\"response\",\"ok\":" + (ok ? "true" : "false");
    if (!result_json.empty()) out += ",\"result\":" + std::string(result_json);
    if (!error.empty()) out += ",\"error\":" + quoted(error);
    out += "}";
    return out;
}

Result<HostProtocolEnvelope> HostProtocolV1::parse(std::string_view json) noexcept {
    HostProtocolEnvelope env;
    std::string protocol;
    if (!get_string_field(json, "protocol", protocol) || protocol != kProtocolName) {
        return make_error(ErrorCode::InvalidFormat, "host protocol name mismatch");
    }
    if (!get_u32_field(json, "version", env.version) || env.version != kVersion) {
        return make_error(ErrorCode::UnsupportedVersion, "host protocol version mismatch");
    }
    if (!get_string_field(json, "type", env.type)) {
        return make_error(ErrorCode::InvalidFormat, "host protocol message type missing");
    }
    (void)get_u32_field(json, "id", env.id);
    (void)get_string_field(json, "method", env.method);
    (void)get_string_field(json, "error", env.error);
    (void)get_bool_field(json, "ok", env.ok);
    std::string raw;
    if (find_member(json, "params", raw)) env.payload_json = std::move(raw);
    else if (find_member(json, "result", raw)) env.payload_json = std::move(raw);
    return env;
}

Result<HostProtocolEnvelope> HostProtocolV1::parse_response(std::string_view json,
                                                            uint32_t expected_id) noexcept {
    auto env = parse(json);
    if (!env) return std::unexpected(env.error());
    if (env->type != "response") {
        return make_error(ErrorCode::InvalidFormat, "host protocol message is not a response");
    }
    if (expected_id != 0 && env->id != expected_id) {
        return make_error(ErrorCode::InvalidFormat, "host response id mismatch");
    }
    return env;
}

std::string HostProtocolV1::base64_encode(std::span<const std::byte> data) {
    static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t b0 = static_cast<uint8_t>(data[i]);
        const uint32_t b1 = (i + 1 < data.size()) ? static_cast<uint8_t>(data[i + 1]) : 0u;
        const uint32_t b2 = (i + 2 < data.size()) ? static_cast<uint8_t>(data[i + 2]) : 0u;
        const uint32_t t = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(t >> 18) & 0x3F]);
        out.push_back(kTbl[(t >> 12) & 0x3F]);
        out.push_back((i + 1 < data.size()) ? kTbl[(t >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < data.size()) ? kTbl[t & 0x3F] : '=');
    }
    return out;
}

Result<std::vector<std::byte>> HostProtocolV1::base64_decode(std::string_view text) noexcept {
    auto value = [](char c) noexcept -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    if (text.size() % 4 != 0) return make_error(ErrorCode::InvalidFormat, "invalid base64 length");
    std::vector<std::byte> out;
    out.reserve((text.size() / 4) * 3);
    for (size_t i = 0; i < text.size(); i += 4) {
        const int a = value(text[i]);
        const int b = value(text[i + 1]);
        const int c = text[i + 2] == '=' ? -2 : value(text[i + 2]);
        const int d = text[i + 3] == '=' ? -2 : value(text[i + 3]);
        if (a < 0 || b < 0 || c == -1 || d == -1) {
            return make_error(ErrorCode::InvalidFormat, "invalid base64 character");
        }
        const uint32_t t = (static_cast<uint32_t>(a) << 18) | (static_cast<uint32_t>(b) << 12) |
                           (static_cast<uint32_t>(c < 0 ? 0 : c) << 6) |
                           static_cast<uint32_t>(d < 0 ? 0 : d);
        out.push_back(static_cast<std::byte>((t >> 16) & 0xFF));
        if (c >= 0) out.push_back(static_cast<std::byte>((t >> 8) & 0xFF));
        if (d >= 0) out.push_back(static_cast<std::byte>(t & 0xFF));
    }
    return out;
}

} // namespace moonlite::platform
