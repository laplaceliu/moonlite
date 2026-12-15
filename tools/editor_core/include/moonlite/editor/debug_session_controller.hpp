#pragma once

#include "moonlite/editor/play_mode_session.hpp"
#include "moonlite/script/dap_server.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::editor {

// Worker-side DAP bridge: forwards raw DAP JSON bodies to the engine DapSession/LuauVm,
// couples `launch`/`attach` with Play Mode enter and `disconnect` with zero-residue
// rollback, and queues asynchronous stopped events hit during Worker ticks.
class DebugSessionController {
public:
    explicit DebugSessionController(script::LuauVm& vm, PlayModeSession& play) noexcept;
    ~DebugSessionController() noexcept;

    DebugSessionController(const DebugSessionController&) = delete;
    DebugSessionController& operator=(const DebugSessionController&) = delete;

    void attach_vm(script::LuauVm& vm) noexcept;
    void set_play_callbacks(std::function<bool()> enter_play, std::function<bool()> exit_play) noexcept;
    void configure_launch(std::string_view module, std::string_view fn_name = "on_update",
                          double arg_dt = 1.0 / 60.0) noexcept;

    // Input one DAP JSON body (without Content-Length); returns zero or more JSON messages.
    std::vector<std::string> handle_request(std::string_view dap_json);
    void tick(double dt_seconds) noexcept;
    bool paused() const noexcept;
    bool active() const noexcept { return active_; }

    std::vector<std::string> drain_events();
    // Pops a single queued event message (used by the polling C ABI).
    bool poll_event(std::string& out);
    void reset() noexcept;

private:
    script::LuauVm* vm_{nullptr};
    std::unique_ptr<script::DapSession> dap_;
    std::function<bool()> enter_play_;
    std::function<bool()> exit_play_;
    std::vector<std::string> events_;
    std::string configured_module_;
    std::string configured_fn_{"on_update"};
    double configured_dt_{1.0 / 60.0};
    bool active_{false};
};

} // namespace moonlite::editor
