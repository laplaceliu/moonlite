#include "moonlite/platform/platform_host.hpp"

#include <cstdio>
#include <span>
#include <string>
#include <vector>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite::platform {

VoidResult HeadlessPlatformHost::write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept {
    for (auto& kv : cloud_saves_) {
        if (kv.first == key) {
            kv.second.assign(data.begin(), data.end());
            return {};
        }
    }
    cloud_saves_.emplace_back(std::string(key), std::vector<std::byte>(data.begin(), data.end()));
    return {};
}

Result<std::vector<std::byte>> HeadlessPlatformHost::read_cloud_save(std::string_view key) noexcept {
    for (const auto& kv : cloud_saves_) {
        if (kv.first == key) {
            return kv.second;
        }
    }
    return make_error(ErrorCode::NotFound, "cloud save key not found");
}

void WebPlatformHost::post_host_event(std::string_view type, std::string_view json_payload) const noexcept {
#if defined(__EMSCRIPTEN__)
    const std::string t(type);
    const std::string p(json_payload);
    EM_ASM({
        if (typeof window !== 'undefined' && window.parent && window.parent.postMessage) {
            window.parent.postMessage({ source: 'moonlite-engine', type: UTF8ToString($0), payload: UTF8ToString($1) }, '*');
        }
    }, t.c_str(), p.c_str());
#else
    (void)type;
    (void)json_payload;
#endif
}

void WebPlatformHost::on_graphics_reset(uint32_t new_generation) noexcept {
    post_host_event("onGraphicsReset", "{\"generation\":" + std::to_string(new_generation) + "}");
}

VoidResult WebPlatformHost::write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept {
    for (auto& kv : local_cache_) {
        if (kv.first == key) {
            kv.second.assign(data.begin(), data.end());
            post_host_event("cloud_save.write", std::string(key));
            return {};
        }
    }
    local_cache_.emplace_back(std::string(key), std::vector<std::byte>(data.begin(), data.end()));
    post_host_event("cloud_save.write", std::string(key));
    return {};
}

Result<std::vector<std::byte>> WebPlatformHost::read_cloud_save(std::string_view key) noexcept {
    for (const auto& kv : local_cache_) {
        if (kv.first == key) return kv.second;
    }
    return make_error(ErrorCode::NotFound, "cloud save key missing");
}

VoidResult WebPlatformHost::submit_leaderboard(std::string_view board, int64_t score) noexcept {
    post_host_event("leaderboard.submit",
                    "{\"board\":\"" + std::string(board) + "\",\"score\":" + std::to_string(score) + "}");
    return {};
}

Result<bool> WebPlatformHost::purchase_iap(std::string_view product_id) noexcept {
    post_host_event("iap.purchase", "{\"product\":\"" + std::string(product_id) + "\"}");
    return true;
}

VoidResult WebPlatformHost::send_multiplayer_message(std::string_view channel,
                                                     std::span<const std::byte> payload) noexcept {
    post_host_event("multiplayer.send",
                    "{\"channel\":\"" + std::string(channel) + "\",\"bytes\":" + std::to_string(payload.size()) + "}");
    return {};
}

} // namespace moonlite::platform
