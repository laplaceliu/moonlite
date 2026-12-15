#pragma once

#include <cstdint>
#include <string>

namespace moonlite::forge {

// Runs the Forge JSON-RPC daemon over RFC 6455 WebSocket text frames.
// One JSON-RPC message per frame; `daemon.shutdown` stops the loop and returns 0.
int run_ws_daemon(std::string default_workspace, uint16_t port = 9455);

} // namespace moonlite::forge
