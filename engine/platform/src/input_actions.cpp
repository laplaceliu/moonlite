#include "moonlite/platform/input_actions.hpp"

#include <algorithm>
#include <cmath>

namespace moonlite::platform {

void InputActionMap::bind_action(std::string_view action_name, InputBinding binding) noexcept {
    actions_[std::string(action_name)].bindings.push_back(binding);
}

void InputActionMap::rebind_action(std::string_view action_name, InputBinding binding) noexcept {
    auto& st = actions_[std::string(action_name)];
    st.bindings.clear();
    st.bindings.push_back(binding);
}

void InputActionMap::clear_action(std::string_view action_name) noexcept {
    actions_.erase(std::string(action_name));
}

void InputActionMap::register_default_actions() noexcept {
    rebind_action("MoveX", {InputSourceKind::MoveAxisX, 0, 1.0f, 0.08f});
    bind_action("MoveX", {InputSourceKind::GamepadAxis, 0, 1.0f, 0.15f});
    rebind_action("MoveY", {InputSourceKind::MoveAxisY, 0, 1.0f, 0.08f});
    bind_action("MoveY", {InputSourceKind::GamepadAxis, 1, -1.0f, 0.15f});
    rebind_action("Fire", {InputSourceKind::ButtonBit, InputSnapshot::kBtnFire, 1.0f, 0.0f});
    bind_action("Fire", {InputSourceKind::GamepadButton, 1u << 0, 1.0f, 0.0f});
    rebind_action("Shockwave", {InputSourceKind::ButtonBit, InputSnapshot::kBtnShockwave, 1.0f, 0.0f});
    rebind_action("Dash", {InputSourceKind::ButtonBit, InputSnapshot::kBtnDash, 1.0f, 0.0f});
    rebind_action("Flare", {InputSourceKind::ButtonBit, InputSnapshot::kBtnFlare, 1.0f, 0.0f});
    rebind_action("SwitchWeapon", {InputSourceKind::ButtonBit, InputSnapshot::kBtnWeaponSwitch, 1.0f, 0.0f});
}

void InputActionMap::update(const InputSnapshot& snapshot, const RawGamepadState& gamepad) noexcept {
    for (auto& [_, st] : actions_) {
        st.was_down = st.is_down;
        float combined = 0.0f;
        for (const auto& b : st.bindings) {
            float raw = 0.0f;
            switch (b.kind) {
            case InputSourceKind::ButtonBit:
                raw = ((snapshot.buttons_mask & b.code) != 0) ? 1.0f : 0.0f;
                break;
            case InputSourceKind::MoveAxisX:
                raw = snapshot.move_x;
                break;
            case InputSourceKind::MoveAxisY:
                raw = snapshot.move_y;
                break;
            case InputSourceKind::LookAxisX:
                raw = snapshot.look_dx;
                break;
            case InputSourceKind::LookAxisY:
                raw = snapshot.look_dy;
                break;
            case InputSourceKind::MouseX:
                raw = snapshot.mouse_x;
                break;
            case InputSourceKind::MouseY:
                raw = snapshot.mouse_y;
                break;
            case InputSourceKind::GamepadAxis:
                if (gamepad.connected && b.code < 6) raw = gamepad.axes[b.code];
                break;
            case InputSourceKind::GamepadButton:
                if (gamepad.connected && (gamepad.buttons & b.code) != 0) raw = 1.0f;
                break;
            }
            if (std::abs(raw) < b.deadzone) raw = 0.0f;
            const float scaled = raw * b.scale;
            if (std::abs(scaled) > std::abs(combined)) {
                combined = scaled;
            }
        }
        st.value = std::clamp(combined, -1.0f, 1.0f);
        st.is_down = std::abs(st.value) >= 0.5f;
    }
}

float InputActionMap::axis(std::string_view action_name) const noexcept {
    auto it = actions_.find(std::string(action_name));
    return (it == actions_.end()) ? 0.0f : it->second.value;
}

bool InputActionMap::down(std::string_view action_name) const noexcept {
    auto it = actions_.find(std::string(action_name));
    return it != actions_.end() && it->second.is_down;
}

bool InputActionMap::pressed(std::string_view action_name) const noexcept {
    auto it = actions_.find(std::string(action_name));
    return it != actions_.end() && it->second.is_down && !it->second.was_down;
}

bool InputActionMap::released(std::string_view action_name) const noexcept {
    auto it = actions_.find(std::string(action_name));
    return it != actions_.end() && !it->second.is_down && it->second.was_down;
}

} // namespace moonlite::platform
