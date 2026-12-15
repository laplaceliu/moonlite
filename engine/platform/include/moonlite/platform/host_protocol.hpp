#pragma once

#include "moonlite/core/error.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::platform {

// Standardized postMessage Host Protocol v1 used by MoonLite web storefronts.
// Envelope: {"protocol":"moonlite.host","version":1,"id":N,"type":"request|response|event","method":"...", ...}
struct HostProtocolEnvelope {
    uint32_t version{0};
    uint32_t id{0};
    std::string type;       // request | response | event
    std::string method;     // request/event method
    std::string payload_json; // params (request/event) or result (response)
    bool ok{true};
    std::string error;
};

class HostProtocolV1 {
public:
    static constexpr uint32_t kVersion = 1;
    static constexpr std::string_view kProtocolName = "moonlite.host";
    static constexpr std::string_view kCapabilitiesJson =
        "[\"cloud_save\",\"leaderboard\",\"iap\",\"multiplayer\",\"webtransport\"]";

    static std::string make_hello(std::string_view app_id, std::string_view session_id,
                                  std::string_view engine_version = "0.1.0");
    static std::string make_request(uint32_t id, std::string_view method,
                                    std::string_view params_json,
                                    std::string_view app_id = {});
    static std::string make_event(std::string_view method, std::string_view params_json,
                                  std::string_view app_id = {});
    static std::string make_response(uint32_t id, bool ok,
                                     std::string_view result_json = {},
                                     std::string_view error = {});

    static Result<HostProtocolEnvelope> parse(std::string_view json) noexcept;
    static Result<HostProtocolEnvelope> parse_response(std::string_view json,
                                                       uint32_t expected_id) noexcept;

    static std::string base64_encode(std::span<const std::byte> data);
    static Result<std::vector<std::byte>> base64_decode(std::string_view text) noexcept;
};

} // namespace moonlite::platform
