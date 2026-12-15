#pragma once

#include "moonlite/editor/editor_command_bus.hpp"

#include <string>
#include <string_view>

namespace moonlite::editor {

// JSON-RPC 2.0 facade over EditorCommandBus for local MCP / WebSocket AI agents.
// Supports batched commands, transactions (single Undo unit) and Undo/Redo state sync.
class EditorCommandService {
public:
    explicit EditorCommandService(EditorCommandBus& bus) noexcept : bus_(bus) {}

    // Handles one JSON-RPC 2.0 request body (without Content-Length/frame headers).
    // Returns the JSON response body, or an empty string for notifications.
    std::string handle_json_rpc(std::string_view request_json);

private:
    EditorCommandBus& bus_;
};

} // namespace moonlite::editor
