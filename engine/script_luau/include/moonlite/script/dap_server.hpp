#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/script/luau_vm.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::script {

// Lightweight Debug Adapter Protocol (DAP) bridge for LuauVm's debug hook.
// Wire framing is standard `Content-Length: N\r\n\r\n<json>` over any transport
// (stdio, pipe, or WebSocket) while this class focuses on protocol semantics.
class DapSession {
public:
    explicit DapSession(LuauVm& vm) noexcept;
    ~DapSession() noexcept = default;

    DapSession(const DapSession&) = delete;
    DapSession& operator=(const DapSession&) = delete;

    void attach(LuauVm& vm) noexcept;
    LuauVm* vm() const noexcept { return vm_; }
    void enable(bool enabled) noexcept;

    // Runs a script/module using the attached VM debugger. When a breakpoint/step stops
    // execution, a DAP `stopped` event is queued and the VM remains paused for `continue`.
    VoidResult launch_source(std::string_view source, std::string_view chunk_name) noexcept;
    VoidResult launch_module(std::string_view module, std::string_view fn_name,
                             double arg_dt = 0.0) noexcept;

    // Configures a module/function that is automatically launched once the client sends
    // `launch` (or `attach`) followed by `configurationDone`. This lets an IDE set
    // breakpoints before the script starts running.
    void configure_launch(std::string_view module, std::string_view fn_name,
                          double arg_dt = 0.0) noexcept;
    bool launch_configured() const noexcept { return launch_configured_; }
    bool launch_started() const noexcept { return launch_started_; }

    // Handles one DAP JSON body (without the Content-Length header) and returns zero or
    // more framed DAP messages (response + events) concatenated in order.
    std::string handle_json(std::string_view json);

    // Parses one or more framed DAP messages and returns concatenated framed replies.
    std::string handle_framed(std::string_view framed);

    // Polls the VM for an asynchronous breakpoint/step stop that occurred outside a DAP
    // request (e.g. during a Worker tick), returning zero or more framed DAP messages.
    std::string poll_vm_pause_event();

    // Framing helpers.
    static std::string frame(std::string_view json);
    static Result<std::string> unframe_one(std::string_view data, size_t& consumed) noexcept;

    uint32_t last_sequence() const noexcept { return seq_; }
    const std::string& unconsumed_output() const noexcept { return pending_output_; }

private:
    void queue_event(std::string_view event, std::string_view body_json = {});
    void queue_response(uint32_t request_seq, std::string_view command, bool success,
                        std::string_view body_json = {}, std::string_view message = {});
    void queue_stopped_for_current_state();
    std::string make_json_response(uint32_t request_seq, std::string_view command, bool success,
                                   std::string_view body_json, std::string_view message);
    std::string make_json_event(std::string_view event, std::string_view body_json);
    void drain_events(std::string& out);

    LuauVm* vm_{nullptr};
    uint32_t seq_{1};
    uint32_t thread_id_{1};
    std::string pending_output_;
    bool launch_configured_{false};
    bool launch_requested_{false};
    bool launch_started_{false};
    bool vm_pause_event_sent_{false};
    std::string launch_module_;
    std::string launch_fn_{"on_update"};
    double launch_arg_dt_{1.0 / 60.0};
};

} // namespace moonlite::script
