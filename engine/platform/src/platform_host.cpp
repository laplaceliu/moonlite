#include "moonlite/platform/platform_host.hpp"

#include <span>
#include <vector>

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

} // namespace moonlite::platform
