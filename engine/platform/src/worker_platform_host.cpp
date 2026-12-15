#include "moonlite/platform/worker_platform_host.hpp"

namespace moonlite::platform {

bool WorkerPlatformHost::poll_events() noexcept {
    input_.pressed_mask = input_.buttons_mask & ~prev_buttons_;
    prev_buttons_ = input_.buttons_mask;
    return !quit_requested_;
}

VoidResult WorkerPlatformHost::write_cloud_save(std::string_view key,
                                                std::span<const std::byte> data) noexcept {
    (void)key;
    (void)data;
    return {};
}

Result<std::vector<std::byte>> WorkerPlatformHost::read_cloud_save(std::string_view key) noexcept {
    return make_error(ErrorCode::NotFound, std::string("worker cloud save not present: ") + std::string(key));
}

void WorkerPlatformHost::push_input(const InputSnapshot& frame) noexcept {
    input_.move_x = frame.move_x;
    input_.move_y = frame.move_y;
    input_.look_dx = frame.look_dx;
    input_.look_dy = frame.look_dy;
    input_.buttons_mask = frame.buttons_mask;
    input_.mouse_x = frame.mouse_x;
    input_.mouse_y = frame.mouse_y;
    input_.viz_mode_key = frame.viz_mode_key;
}

} // namespace moonlite::platform
