#pragma once

#include "moonlite/platform/platform_host.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::platform {

enum class InputSourceKind : uint8_t {
    ButtonBit = 0, // Bitmask on InputSnapshot::buttons_mask
    MoveAxisX = 1, // InputSnapshot::move_x
    MoveAxisY = 2, // InputSnapshot::move_y
    LookAxisX = 3, // InputSnapshot::look_dx
    LookAxisY = 4, // InputSnapshot::look_dy
    MouseX = 5,    // InputSnapshot::mouse_x
    MouseY = 6,    // InputSnapshot::mouse_y
    GamepadAxis = 7,
    GamepadButton = 8,
};

struct InputBinding {
    InputSourceKind kind{InputSourceKind::ButtonBit};
    uint32_t code{0};     // Bit mask or gamepad button/axis index
    float scale{1.0f};    // Multiplier (e.g., -1.0 for inverted axis)
    float deadzone{0.1f}; // Analog deadzone
};

struct RawGamepadState {
    float axes[6]{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t buttons{0};
    bool connected{false};
};

// Action-based Input System with runtime rebinding, analog deadzones, and keyboard/mouse/gamepad unification.
class InputActionMap {
public:
    void bind_action(std::string_view action_name, InputBinding binding) noexcept;
    void rebind_action(std::string_view action_name, InputBinding binding) noexcept;
    void clear_action(std::string_view action_name) noexcept;

    // Populate default twin-stick / 3D action bindings ("MoveX", "MoveY", "Fire", "Dash", "Shockwave", "Flare", "SwitchWeapon")
    void register_default_actions() noexcept;

    void update(const InputSnapshot& snapshot, const RawGamepadState& gamepad = {}) noexcept;

    float axis(std::string_view action_name) const noexcept;
    bool down(std::string_view action_name) const noexcept;
    bool pressed(std::string_view action_name) const noexcept;
    bool released(std::string_view action_name) const noexcept;

private:
    struct ActionState {
        std::vector<InputBinding> bindings;
        float value{0.0f};
        bool is_down{false};
        bool was_down{false};
    };

    std::unordered_map<std::string, ActionState> actions_;
};

} // namespace moonlite::platform
