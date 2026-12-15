#include "moonlite/script/dap_server.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace moonlite::script {

namespace {

// ---------------- Minimal JSON DOM (no exceptions / RTTI) ----------------

struct JValue {
    enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };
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
    std::string_view as_string(std::string_view fallback = {}) const noexcept {
        return type == Type::String ? std::string_view(str) : fallback;
    }
    int as_int(int fallback = 0) const noexcept {
        return type == Type::Number ? static_cast<int>(number) : fallback;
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
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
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
        if (c == 't' && s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.type = JValue::Type::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f' && s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.type = JValue::Type::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n' && s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.type = JValue::Type::Null;
            return true;
        }
        return parse_number(out);
    }

    bool parse_object(JValue& out, int depth) noexcept {
        out.type = JValue::Type::Object;
        ++pos_; // {
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != '"') return false;
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            JValue val;
            if (!parse_value(val, depth)) return false;
            out.object.emplace_back(std::move(key), std::move(val));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_array(JValue& out, int depth) noexcept {
        out.type = JValue::Type::Array;
        ++pos_; // [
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
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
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
            if (c == '\\') {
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
                        // UTF-8 encode (BMP only, sufficient for DAP identifiers/paths).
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
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_number(JValue& out) noexcept {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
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

std::string json_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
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
    return out;
}

std::string quoted(std::string_view s) {
    std::string out = "\"";
    out += json_escape(s);
    out += "\"";
    return out;
}

std::string chunk_from_source(const JValue& args) {
    const JValue* source = args.find("source");
    if (!source) return {};
    std::string raw;
    if (const JValue* name = source->find("name"); name && name->type == JValue::Type::String) {
        raw = name->str;
    }
    if (raw.empty()) {
        if (const JValue* path = source->find("path"); path && path->type == JValue::Type::String) {
            raw = path->str;
        }
    }
    if (raw.empty()) return {};
    const size_t slash = raw.find_last_of("/\\");
    if (slash != std::string::npos) raw = raw.substr(slash + 1);
    const size_t dot = raw.find_last_of('.');
    if (dot != std::string::npos) raw = raw.substr(0, dot);
    return raw;
}

void append_breakpoint_list(const std::vector<uint32_t>& ids, std::string& out) {
    out = "[";
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i) out += ",";
        out += "{\"id\":" + std::to_string(ids[i]) + ",\"verified\":true}";
    }
    out += "]";
}

} // namespace

DapSession::DapSession(LuauVm& vm) noexcept : vm_(&vm) {}

void DapSession::attach(LuauVm& vm) noexcept {
    vm_ = &vm;
}

void DapSession::enable(bool enabled) noexcept {
    if (vm_) vm_->set_debugger_enabled(enabled);
}

std::string DapSession::frame(std::string_view json) {
    std::string out = "Content-Length: " + std::to_string(json.size()) + "\r\n\r\n";
    out.append(json.data(), json.size());
    return out;
}

Result<std::string> DapSession::unframe_one(std::string_view data, size_t& consumed) noexcept {
    consumed = 0;
    const size_t header_end = data.find("\r\n\r\n");
    if (header_end == std::string_view::npos) {
        return make_error(ErrorCode::InvalidFormat, "DAP header incomplete");
    }
    size_t length = std::string_view::npos;
    size_t line_start = 0;
    while (line_start < header_end) {
        const size_t line_end = data.find("\r\n", line_start);
        if (line_end == std::string_view::npos || line_end > header_end) break;
        const std::string_view line = data.substr(line_start, line_end - line_start);
        constexpr std::string_view kPrefix = "Content-Length:";
        if (line.size() >= kPrefix.size() &&
            std::equal(kPrefix.begin(), kPrefix.end(), line.begin(),
                       [](char a, char b) {
                           return std::tolower(static_cast<unsigned char>(a)) ==
                                  std::tolower(static_cast<unsigned char>(b));
                       })) {
            std::string_view num = line.substr(kPrefix.size());
            while (!num.empty() && (num.front() == ' ' || num.front() == '\t')) num.remove_prefix(1);
            length = 0;
            for (char c : num) {
                if (c < '0' || c > '9') break;
                length = length * 10 + static_cast<size_t>(c - '0');
            }
        }
        line_start = line_end + 2;
    }
    if (length == std::string_view::npos) {
        return make_error(ErrorCode::InvalidFormat, "DAP Content-Length missing");
    }
    const size_t body_start = header_end + 4;
    if (body_start + length > data.size()) {
        return make_error(ErrorCode::InvalidFormat, "DAP body incomplete");
    }
    consumed = body_start + length;
    return std::string(data.substr(body_start, length));
}

void DapSession::queue_response(uint32_t request_seq, std::string_view command, bool success,
                                std::string_view body_json, std::string_view message) {
    pending_output_ += frame(make_json_response(request_seq, command, success, body_json, message));
}

void DapSession::queue_event(std::string_view event, std::string_view body_json) {
    pending_output_ += frame(make_json_event(event, body_json));
}

void DapSession::drain_events(std::string& out) {
    out += pending_output_;
    pending_output_.clear();
}

std::string DapSession::make_json_response(uint32_t request_seq, std::string_view command,
                                           bool success, std::string_view body_json,
                                           std::string_view message) {
    std::string out = "{\"seq\":" + std::to_string(seq_++) +
                      ",\"type\":\"response\",\"request_seq\":" + std::to_string(request_seq) +
                      ",\"success\":" + (success ? "true" : "false") +
                      ",\"command\":" + quoted(command);
    if (!message.empty()) out += ",\"message\":" + quoted(message);
    if (!body_json.empty()) out += ",\"body\":" + std::string(body_json);
    out += "}";
    return out;
}

std::string DapSession::make_json_event(std::string_view event, std::string_view body_json) {
    std::string out = "{\"seq\":" + std::to_string(seq_++) +
                      ",\"type\":\"event\",\"event\":" + quoted(event);
    if (!body_json.empty()) out += ",\"body\":" + std::string(body_json);
    out += "}";
    return out;
}

void DapSession::queue_stopped_for_current_state() {
    if (!vm_ || !vm_->debug_paused()) return;
    vm_pause_event_sent_ = true;
    const auto& st = vm_->debug_state();
    std::string reason = "pause";
    if (st.reason == DebugPauseReason::Breakpoint) reason = "breakpoint";
    else if (st.reason == DebugPauseReason::Step) reason = "step";
    std::string body = "{\"reason\":" + quoted(reason) +
                       ",\"threadId\":" + std::to_string(thread_id_) +
                       ",\"allThreadsStopped\":true";
    if (st.breakpoint_id != 0) {
        body += ",\"hitBreakpointIds\":[" + std::to_string(st.breakpoint_id) + "]";
    }
    body += "}";
    queue_event("stopped", body);
}

VoidResult DapSession::launch_source(std::string_view source, std::string_view chunk_name) noexcept {
    if (!vm_) return make_error(ErrorCode::InternalError, "DAP session has no VM");
    vm_->set_debugger_enabled(true);
    auto res = vm_->exec_source(source, chunk_name);
    if (!res) return res;
    if (vm_->debug_paused()) {
        queue_stopped_for_current_state();
    } else {
        queue_event("terminated");
    }
    return {};
}

VoidResult DapSession::launch_module(std::string_view module, std::string_view fn_name,
                                     double arg_dt) noexcept {
    if (!vm_) return make_error(ErrorCode::InternalError, "DAP session has no VM");
    vm_->set_debugger_enabled(true);
    auto res = vm_->call_module_function(module, fn_name, arg_dt);
    if (!res) return res;
    if (vm_->debug_paused()) {
        queue_stopped_for_current_state();
    } else {
        queue_event("terminated");
    }
    return {};
}

void DapSession::configure_launch(std::string_view module, std::string_view fn_name,
                                  double arg_dt) noexcept {
    launch_module_ = std::string(module);
    launch_fn_ = fn_name.empty() ? std::string("on_update") : std::string(fn_name);
    launch_arg_dt_ = arg_dt;
    launch_configured_ = !launch_module_.empty();
    launch_requested_ = false;
    launch_started_ = false;
}

std::string DapSession::handle_json(std::string_view json) {
    JValue root;
    JsonParser parser(json);
    if (!parser.parse(root) || root.type != JValue::Type::Object) {
        queue_response(0, "invalid", false, {}, "malformed JSON");
        std::string out;
        drain_events(out);
        return out;
    }
    const JValue* seq_v = root.find("seq");
    const uint32_t request_seq = seq_v ? static_cast<uint32_t>(std::max(0, seq_v->as_int(0))) : 0;
    const JValue* cmd_v = root.find("command");
    const std::string command = cmd_v && cmd_v->type == JValue::Type::String ? cmd_v->str : "";
    const JValue* args_v = root.find("arguments");
    static const JValue kEmptyArgs{};
    const JValue& args = args_v ? *args_v : kEmptyArgs;

    if (command == "initialize") {
        vm_->set_debugger_enabled(true);
        queue_response(request_seq, command, true,
                       "\"supportsConfigurationDoneRequest\":true,"
                       "\"supportsStepBack\":false,"
                       "\"supportsEvaluateForHovers\":false,"
                       "\"supportsConditionalBreakpoints\":false,"
                       "\"supportsFunctionBreakpoints\":false,"
                       "\"supportsSetVariable\":false,"
                       "\"supportsTerminateRequest\":false,"
                       "\"exceptionBreakpointFilters\":[]");
        queue_event("initialized");
    } else if (command == "setBreakpoints") {
        const std::string chunk = chunk_from_source(args);
        std::vector<uint32_t> lines;
        if (const JValue* bps = args.find("breakpoints"); bps && bps->type == JValue::Type::Array) {
            for (const auto& bp : bps->array) {
                if (bp.type != JValue::Type::Object) continue;
                if (const JValue* line = bp.find("line")) {
                    const int l = line->as_int(0);
                    if (l > 0) lines.push_back(static_cast<uint32_t>(l));
                }
            }
        }
        std::vector<uint32_t> ids;
        if (!chunk.empty()) ids = vm_->set_breakpoints(chunk, lines);
        std::string body = "\"breakpoints\":";
        append_breakpoint_list(ids, body);
        queue_response(request_seq, command, true, body);
    } else if (command == "configurationDone") {
        queue_response(request_seq, command, true);
        if (launch_configured_ && !launch_started_ && launch_requested_) {
            launch_started_ = true;
            auto res = launch_module(launch_module_, launch_fn_, launch_arg_dt_);
            if (!res) {
                queue_event("output", "{\"category\":\"stderr\",\"output\":\"launch failed\\n\"}");
                queue_event("terminated");
            }
        }
    } else if (command == "continue") {
        if (vm_->debug_paused()) {
            auto res = vm_->debug_continue();
            if (!res) {
                queue_response(request_seq, command, false, {}, "continue failed");
            } else {
                queue_response(request_seq, command, true, "\"allThreadsContinued\":true");
                if (vm_->debug_paused()) queue_stopped_for_current_state();
                else {
                    vm_pause_event_sent_ = false;
                    queue_event("terminated");
                }
            }
        } else {
            queue_response(request_seq, command, true, "\"allThreadsContinued\":true");
        }
    } else if (command == "next" || command == "stepIn" || command == "stepOut") {
        VoidResult res;
        if (command == "next") res = vm_->debug_step_over();
        else if (command == "stepIn") res = vm_->debug_step_in();
        else res = vm_->debug_step_out();
        if (!res) {
            queue_response(request_seq, command, false, {}, "step failed");
        } else {
            queue_response(request_seq, command, true);
            if (vm_->debug_paused()) queue_stopped_for_current_state();
            else {
                vm_pause_event_sent_ = false;
                queue_event("terminated");
            }
        }
    } else if (command == "pause") {
        vm_->debug_request_pause();
        queue_response(request_seq, command, true);
    } else if (command == "stackTrace") {
        std::string frames = "[";
        if (vm_->debug_paused()) {
            const auto& stack = vm_->debug_state().stack;
            for (size_t i = 0; i < stack.size(); ++i) {
                if (i) frames += ",";
                frames += "{\"id\":" + std::to_string(i + 1) +
                          ",\"name\":" + quoted(stack[i].function.empty() ? "frame" : stack[i].function) +
                          ",\"source\":{\"path\":" + quoted(stack[i].chunk + ".luau") +
                          ",\"name\":" + quoted(stack[i].chunk) + "}" +
                          ",\"line\":" + std::to_string(stack[i].line) +
                          ",\"column\":0}";
            }
        }
        frames += "]";
        queue_response(request_seq, command, true,
                       "\"stackFrames\":" + frames +
                       ",\"totalFrames\":" +
                       std::to_string(vm_->debug_paused() ? vm_->debug_state().stack.size() : 0));
    } else if (command == "scopes") {
        queue_response(request_seq, command, true,
                       "\"scopes\":[{\"name\":\"Locals\",\"variablesReference\":1,\"expensive\":false}]");
    } else if (command == "variables") {
        const JValue* ref = args.find("variablesReference");
        const int ref_id = ref ? ref->as_int(0) : 0;
        std::string vars = "[";
        if (ref_id == 1 && vm_->debug_paused()) {
            const auto& locals = vm_->debug_state().locals;
            for (size_t i = 0; i < locals.size(); ++i) {
                if (i) vars += ",";
                vars += "{\"name\":" + quoted(locals[i].name) +
                        ",\"value\":" + quoted(locals[i].value) +
                        ",\"variablesReference\":0}";
            }
        }
        vars += "]";
        queue_response(request_seq, command, true, "\"variables\":" + vars);
    } else if (command == "disconnect" || command == "terminate") {
        if (vm_) vm_->debug_abort();
        if (vm_) vm_->set_debugger_enabled(false);
        vm_pause_event_sent_ = false;
        queue_response(request_seq, command, true);
        queue_event("terminated");
    } else if (command == "threads") {
        queue_response(request_seq, command, true,
                       "\"threads\":[{\"id\":" + std::to_string(thread_id_) +
                       ",\"name\":\"Luau main\"}]");
    } else if (command == "launch" || command == "attach") {
        vm_->set_debugger_enabled(true);
        if (const JValue* module = args.find("module"); module && module->type == JValue::Type::String) {
            launch_module_ = module->str;
        } else if (const JValue* program = args.find("program"); program && program->type == JValue::Type::String) {
            std::string path = program->str;
            const auto scripts_pos = path.find("scripts/");
            if (scripts_pos != std::string::npos) path = path.substr(scripts_pos + 8);
            const auto slash = path.find_last_of("/\\");
            if (slash != std::string::npos) path = path.substr(slash + 1);
            const auto dot = path.find_last_of('.');
            if (dot != std::string::npos) path = path.substr(0, dot);
            launch_module_ = path;
        }
        if (const JValue* fn = args.find("function"); fn && fn->type == JValue::Type::String && !fn->str.empty()) {
            launch_fn_ = fn->str;
        }
        if (const JValue* dt = args.find("dt"); dt && dt->type == JValue::Type::Number && dt->number > 0.0) {
            launch_arg_dt_ = dt->number;
        }
        launch_configured_ = !launch_module_.empty();
        launch_requested_ = true;
        launch_started_ = false;
        vm_pause_event_sent_ = false;
        queue_response(request_seq, command, true);
    } else {
        queue_response(request_seq, command, false, {}, "unsupported command");
    }

    std::string out;
    drain_events(out);
    return out;
}

std::string DapSession::poll_vm_pause_event() {
    if (!vm_) return {};
    if (!vm_->debug_paused()) {
        vm_pause_event_sent_ = false;
        return {};
    }
    if (vm_pause_event_sent_) return {};
    queue_stopped_for_current_state();
    std::string out;
    drain_events(out);
    return out;
}

std::string DapSession::handle_framed(std::string_view framed) {
    std::string out;
    size_t offset = 0;
    while (offset < framed.size()) {
        size_t consumed = 0;
        auto body = unframe_one(framed.substr(offset), consumed);
        if (!body) break;
        out += handle_json(*body);
        offset += consumed;
    }
    return out;
}

} // namespace moonlite::script
