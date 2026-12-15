#include "moonlite/editor/debug_session_controller.hpp"

#include <cctype>
#include <utility>

namespace moonlite::editor {

namespace {

std::string extract_json_string_field(std::string_view json, std::string_view key) {
    std::string pattern;
    pattern.reserve(key.size() + 2);
    pattern.push_back('"');
    pattern.append(key);
    pattern.push_back('"');
    size_t pos = json.find(pattern);
    if (pos == std::string_view::npos) return {};
    pos += pattern.size();
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != ':') return {};
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '"') return {};
    ++pos;
    std::string out;
    while (pos < json.size()) {
        const char c = json[pos++];
        if (c == '"') break;
        if (c == '\\' && pos < json.size()) {
            out.push_back(json[pos++]);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::vector<std::string> unframe_messages(std::string_view framed) {
    std::vector<std::string> out;
    size_t offset = 0;
    while (offset < framed.size()) {
        size_t consumed = 0;
        auto body = script::DapSession::unframe_one(framed.substr(offset), consumed);
        if (!body || consumed == 0) break;
        out.push_back(std::move(*body));
        offset += consumed;
    }
    return out;
}

} // namespace

DebugSessionController::DebugSessionController(script::LuauVm& vm, PlayModeSession& play) noexcept
    : vm_(&vm), dap_(std::make_unique<script::DapSession>(vm)) {
    (void)play;
}

DebugSessionController::~DebugSessionController() noexcept = default;

void DebugSessionController::attach_vm(script::LuauVm& vm) noexcept {
    vm_ = &vm;
    if (dap_) {
        dap_->attach(vm);
        if (!configured_module_.empty()) {
            dap_->configure_launch(configured_module_, configured_fn_, configured_dt_);
        }
    }
}

void DebugSessionController::set_play_callbacks(std::function<bool()> enter_play,
                                                std::function<bool()> exit_play) noexcept {
    enter_play_ = std::move(enter_play);
    exit_play_ = std::move(exit_play);
}

void DebugSessionController::configure_launch(std::string_view module, std::string_view fn_name,
                                              double arg_dt) noexcept {
    configured_module_ = std::string(module);
    configured_fn_ = fn_name.empty() ? std::string("on_update") : std::string(fn_name);
    configured_dt_ = arg_dt > 0.0 ? arg_dt : 1.0 / 60.0;
    if (dap_) dap_->configure_launch(configured_module_, configured_fn_, configured_dt_);
}

std::vector<std::string> DebugSessionController::handle_request(std::string_view dap_json) {
    std::vector<std::string> out;
    if (!dap_ || !vm_) return out;
    const std::string command = extract_json_string_field(dap_json, "command");
    if (command == "initialize") active_ = true;
    if ((command == "launch" || command == "attach") && enter_play_) {
        (void)enter_play_();
        active_ = true;
    }
    const std::string framed = dap_->handle_json(dap_json);
    out = unframe_messages(framed);
    if (command == "disconnect" || command == "terminate") {
        active_ = false;
        if (exit_play_) (void)exit_play_();
    }
    return out;
}

void DebugSessionController::tick(double dt_seconds) noexcept {
    (void)dt_seconds;
    if (!dap_) return;
    const std::string framed = dap_->poll_vm_pause_event();
    if (framed.empty()) return;
    auto msgs = unframe_messages(framed);
    for (auto& msg : msgs) events_.push_back(std::move(msg));
}

bool DebugSessionController::paused() const noexcept {
    return vm_ && vm_->debug_paused();
}

std::vector<std::string> DebugSessionController::drain_events() {
    std::vector<std::string> out;
    out.swap(events_);
    return out;
}

bool DebugSessionController::poll_event(std::string& out) {
    if (events_.empty()) return false;
    out = std::move(events_.front());
    events_.erase(events_.begin());
    return true;
}

void DebugSessionController::reset() noexcept {
    active_ = false;
    events_.clear();
    if (vm_) {
        vm_->debug_abort();
        vm_->set_debugger_enabled(false);
    }
}

} // namespace moonlite::editor
