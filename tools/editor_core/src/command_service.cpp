#include "moonlite/editor/command_service.hpp"

#include <cctype>
#include <cstdio>

namespace moonlite::editor {

namespace {

struct JsonSpan {
    size_t begin{0};
    size_t end{0};
    size_t length() const noexcept { return end > begin ? end - begin : 0; }
};

void skip_ws(std::string_view s, size_t& p) noexcept {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
}

bool parse_string(std::string_view s, size_t& p, std::string& out) {
    skip_ws(s, p);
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
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (p + 4 > s.size()) return false;
                unsigned cp = 0;
                for (int i = 0; i < 4; ++i) {
                    const char h = s[p++];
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

bool skip_value(std::string_view s, size_t& p, int depth) noexcept {
    if (depth > 48) return false;
    skip_ws(s, p);
    if (p >= s.size()) return false;
    const char c = s[p];
    if (c == '"') {
        ++p;
        while (p < s.size()) {
            const char ch = s[p++];
            if (ch == '\\' && p < s.size()) {
                ++p;
                continue;
            }
            if (ch == '"') return true;
        }
        return false;
    }
    if (c == '{' || c == '[') {
        const char close = c == '{' ? '}' : ']';
        ++p;
        skip_ws(s, p);
        if (p < s.size() && s[p] == close) {
            ++p;
            return true;
        }
        while (p < s.size()) {
            skip_ws(s, p);
            if (c == '{') {
                std::string key;
                if (!parse_string(s, p, key)) return false;
                skip_ws(s, p);
                if (p >= s.size() || s[p] != ':') return false;
                ++p;
            }
            if (!skip_value(s, p, depth + 1)) return false;
            skip_ws(s, p);
            if (p >= s.size()) return false;
            if (s[p] == ',') {
                ++p;
                continue;
            }
            if (s[p] == close) {
                ++p;
                return true;
            }
            return false;
        }
        return false;
    }
    const size_t start = p;
    while (p < s.size()) {
        const char ch = s[p];
        if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') break;
        ++p;
    }
    return p > start;
}

JsonSpan skip_to_value(std::string_view s, size_t& p) noexcept {
    skip_ws(s, p);
    const size_t begin = p;
    if (!skip_value(s, p, 0)) return JsonSpan{begin, begin};
    return JsonSpan{begin, p};
}

bool find_object_field(std::string_view s, JsonSpan object, std::string_view key, JsonSpan& out) {
    if (object.begin >= object.end || object.begin >= s.size() || s[object.begin] != '{') return false;
    size_t p = object.begin + 1;
    skip_ws(s, p);
    if (p < object.end && s[p] == '}') return false;
    while (p < object.end) {
        skip_ws(s, p);
        std::string field;
        if (!parse_string(s, p, field)) return false;
        skip_ws(s, p);
        if (p >= object.end || s[p] != ':') return false;
        ++p;
        const JsonSpan val = skip_to_value(s, p);
        if (val.end == val.begin && val.begin >= s.size()) return false;
        if (field == key) {
            out = val;
            return true;
        }
        skip_ws(s, p);
        if (p < object.end && s[p] == ',') {
            ++p;
            continue;
        }
        if (p < object.end && s[p] == '}') return false;
        return false;
    }
    return false;
}

void append_json_string(std::string& out, std::string_view text) {
    out.push_back('"');
    for (unsigned char c : text) {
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
    out.push_back('"');
}

std::string make_result(std::string_view id_raw, std::string_view result_json) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"id\":";
    if (id_raw.empty()) out += "null";
    else out.append(id_raw.data(), id_raw.size());
    out += ",\"result\":";
    out.append(result_json.data(), result_json.size());
    out.push_back('}');
    return out;
}

std::string make_error(std::string_view id_raw, int code, std::string_view message) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"id\":";
    if (id_raw.empty()) out += "null";
    else out.append(id_raw.data(), id_raw.size());
    out += ",\"error\":{\"code\":" + std::to_string(code) + ",\"message\":";
    append_json_string(out, message);
    out += "}}";
    return out;
}

std::string trim_span(std::string_view s, JsonSpan span) {
    size_t b = span.begin;
    size_t e = span.end;
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

std::string label_from_params(std::string_view request, JsonSpan params, std::string_view fallback) {
    JsonSpan label_span;
    if (params.length() > 0 && params.begin < request.size() && request[params.begin] == '{' &&
        find_object_field(request, params, "label", label_span)) {
        size_t p = label_span.begin;
        std::string label;
        if (parse_string(request, p, label) && !label.empty()) return label;
    }
    return std::string(fallback);
}

std::string commands_from_params(std::string_view request, JsonSpan params) {
    if (params.length() == 0 || params.begin >= request.size()) return {};
    const char first = request[params.begin];
    if (first == '[') return trim_span(request, params);
    if (first != '{') return {};
    JsonSpan commands;
    if (!find_object_field(request, params, "commands", commands)) return {};
    return trim_span(request, commands);
}

} // namespace

std::string EditorCommandService::handle_json_rpc(std::string_view request_json) {
    size_t p = 0;
    skip_ws(request_json, p);
    if (p >= request_json.size() || request_json[p] != '{') {
        return make_error("", -32700, "parse error");
    }
    size_t scan = p;
    if (!skip_value(request_json, scan, 0)) {
        return make_error("", -32700, "parse error");
    }
    const JsonSpan root{p, scan};
    JsonSpan id_span;
    std::string id_raw;
    bool has_id = find_object_field(request_json, root, "id", id_span);
    if (has_id) id_raw = trim_span(request_json, id_span);
    if (id_raw == "null") {
        has_id = false;
        id_raw.clear();
    }
    JsonSpan method_span;
    if (!find_object_field(request_json, root, "method", method_span)) {
        return has_id ? make_error(id_raw, -32600, "invalid request") : std::string();
    }
    size_t mp = method_span.begin;
    std::string method;
    if (!parse_string(request_json, mp, method)) {
        return has_id ? make_error(id_raw, -32600, "invalid request") : std::string();
    }
    JsonSpan params;
    const bool has_params = find_object_field(request_json, root, "params", params);
    auto fail = [&](int code, const std::string& message) {
        return has_id ? make_error(id_raw, code, message) : std::string();
    };

    if (method == "command.dispatch") {
        const std::string commands = has_params ? commands_from_params(request_json, params) : std::string();
        if (commands.empty()) return fail(-32602, "commands array required");
        const auto res = bus_.dispatch_json(commands);
        if (!res.ok) return fail(-32001, res.error.empty() ? "command batch failed" : res.error);
        return has_id ? make_result(id_raw, "{\"ok\":true,\"applied\":" +
                                              std::to_string(res.applied) + "}")
                      : std::string();
    }
    if (method == "command.transaction") {
        const std::string label = has_params ? label_from_params(request_json, params, "AI: batch")
                                             : std::string("AI: batch");
        const std::string commands = has_params ? commands_from_params(request_json, params) : std::string();
        if (commands.empty()) return fail(-32602, "commands array required");
        if (!bus_.begin_transaction(label)) return fail(-32001, "transaction already active");
        const auto res = bus_.dispatch_json(commands);
        if (!res.ok) {
            bus_.abort_transaction();
            return fail(-32001, res.error.empty() ? "command batch failed" : res.error);
        }
        if (!bus_.commit_transaction()) {
            bus_.abort_transaction();
            return fail(-32001, "transaction commit failed");
        }
        std::string result = "{\"ok\":true,\"applied\":" + std::to_string(res.applied) + ",\"label\":";
        append_json_string(result, label);
        result.push_back('}');
        return has_id ? make_result(id_raw, result) : std::string();
    }
    if (method == "command.beginTransaction") {
        const std::string label = has_params ? label_from_params(request_json, params, "Transaction")
                                             : std::string("Transaction");
        if (!bus_.begin_transaction(label)) return fail(-32001, "transaction already active");
        std::string result = "{\"ok\":true,\"label\":";
        append_json_string(result, label);
        result.push_back('}');
        return has_id ? make_result(id_raw, result) : std::string();
    }
    if (method == "command.commitTransaction") {
        if (!bus_.commit_transaction()) return fail(-32001, "no active transaction");
        return has_id ? make_result(id_raw, "{\"ok\":true}") : std::string();
    }
    if (method == "command.abortTransaction") {
        if (!bus_.in_transaction()) return fail(-32001, "no active transaction");
        bus_.abort_transaction();
        return has_id ? make_result(id_raw, "{\"ok\":true}") : std::string();
    }
    if (method == "command.undo" || method == "command.redo") {
        const bool applied = method == "command.undo" ? bus_.undo() : bus_.redo();
        return has_id ? make_result(id_raw, std::string("{\"ok\":true,\"applied\":") +
                                              (applied ? "true" : "false") + "}")
                      : std::string();
    }
    if (method == "command.state") {
        std::string result = "{\"canUndo\":";
        result += bus_.can_undo() ? "true" : "false";
        result += ",\"canRedo\":";
        result += bus_.can_redo() ? "true" : "false";
        result += ",\"inTransaction\":";
        result += bus_.in_transaction() ? "true" : "false";
        result += ",\"undoLabels\":[";
        const auto labels = bus_.undo_labels();
        for (size_t i = 0; i < labels.size(); ++i) {
            if (i > 0) result.push_back(',');
            append_json_string(result, labels[i]);
        }
        result += "]}";
        return has_id ? make_result(id_raw, result) : std::string();
    }
    return fail(-32601, "method not found");
}

} // namespace moonlite::editor
