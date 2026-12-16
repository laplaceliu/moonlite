#include "moonlite/platform/platform_host.hpp"

#if MOONLITE_ENABLE_SDL3
#include <SDL3/SDL.h>
#if defined(__APPLE__)
#include <SDL3/SDL_metal.h>
#endif

#include <algorithm>
#include <cmath>
#endif

namespace moonlite::platform {

#if MOONLITE_ENABLE_SDL3

SdlPlatformHost::SdlPlatformHost(ViewportConfig cfg) noexcept : cfg_(cfg) {}

SdlPlatformHost::~SdlPlatformHost() noexcept {
    if (gamepad_handle_) {
        SDL_CloseGamepad(static_cast<SDL_Gamepad*>(gamepad_handle_));
        gamepad_handle_ = nullptr;
    }
    if (gamepad_init_) {
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        gamepad_init_ = false;
    }
#if defined(__APPLE__)
    if (metal_view_) {
        SDL_Metal_DestroyView(static_cast<SDL_MetalView>(metal_view_));
        metal_view_ = nullptr;
    }
#endif
    if (window_) {
        SDL_DestroyWindow(static_cast<SDL_Window*>(window_));
        window_ = nullptr;
    }
    if (sdl_init_) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        sdl_init_ = false;
    }
}

VoidResult SdlPlatformHost::open_window(bool hidden) noexcept {
    if (!sdl_init_) {
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            return make_error(ErrorCode::InternalError, "SDL_InitSubSystem(VIDEO) failed");
        }
        sdl_init_ = true;
    }
    const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | (hidden ? SDL_WINDOW_HIDDEN : 0);
    SDL_Window* win = SDL_CreateWindow(cfg_.title.c_str(),
                                       static_cast<int>(cfg_.width),
                                       static_cast<int>(cfg_.height),
                                       flags);
    if (!win) {
        return make_error(ErrorCode::InternalError, "SDL_CreateWindow failed");
    }
    window_ = win;
#if defined(__APPLE__)
    metal_view_ = SDL_Metal_CreateView(win);
#endif
    (void)init_gamepad();
    return {};
}

VoidResult SdlPlatformHost::init_gamepad() noexcept {
    if (!gamepad_init_) {
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            return make_error(ErrorCode::InternalError, "SDL_InitSubSystem(GAMEPAD) failed");
        }
        gamepad_init_ = true;
    }
    poll_gamepad();
    return {};
}

void SdlPlatformHost::poll_gamepad() noexcept {
    if (!gamepad_init_) return;
    SDL_UpdateGamepads();
    if (gamepad_handle_ && !SDL_GamepadConnected(static_cast<SDL_Gamepad*>(gamepad_handle_))) {
        SDL_CloseGamepad(static_cast<SDL_Gamepad*>(gamepad_handle_));
        gamepad_handle_ = nullptr;
    }
    if (!gamepad_handle_) {
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        if (ids) {
            for (int i = 0; i < count; ++i) {
                if (SDL_Gamepad* g = SDL_OpenGamepad(ids[i])) {
                    gamepad_handle_ = g;
                    break;
                }
            }
            SDL_free(ids);
        }
    }

    RawGamepadState pad{};
    if (gamepad_handle_) {
        auto* g = static_cast<SDL_Gamepad*>(gamepad_handle_);
        pad.connected = true;
        auto axis = [&](SDL_GamepadAxis a) { return static_cast<float>(SDL_GetGamepadAxis(g, a)) / 32767.0f; };
        pad.axes[0] = std::clamp(axis(SDL_GAMEPAD_AXIS_LEFTX), -1.0f, 1.0f);
        pad.axes[1] = std::clamp(axis(SDL_GAMEPAD_AXIS_LEFTY), -1.0f, 1.0f);
        pad.axes[2] = std::clamp(axis(SDL_GAMEPAD_AXIS_RIGHTX), -1.0f, 1.0f);
        pad.axes[3] = std::clamp(axis(SDL_GAMEPAD_AXIS_RIGHTY), -1.0f, 1.0f);
        pad.axes[4] = std::clamp(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0.0f, 1.0f);
        pad.axes[5] = std::clamp(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0.0f, 1.0f);
        for (int b = 0; b < 16; ++b) {
            if (SDL_GetGamepadButton(g, static_cast<SDL_GamepadButton>(b))) {
                pad.buttons |= (1u << b);
            }
        }
    }
    gamepad_ = pad;

    if (pad.connected) {
        auto deadzone = [](float v) { return std::fabs(v) < 0.15f ? 0.0f : v; };
        const float gx = deadzone(pad.axes[0]);
        const float gy = -deadzone(pad.axes[1]);
        if (std::fabs(gx) > std::fabs(input_.move_x)) input_.move_x = gx;
        if (std::fabs(gy) > std::fabs(input_.move_y)) input_.move_y = gy;
        input_.look_dx += deadzone(pad.axes[2]);
        input_.look_dy += -deadzone(pad.axes[3]);
        uint32_t b = 0;
        if (pad.buttons & (1u << SDL_GAMEPAD_BUTTON_SOUTH)) b |= InputSnapshot::kBtnFire;
        if (pad.buttons & (1u << SDL_GAMEPAD_BUTTON_EAST)) b |= InputSnapshot::kBtnShockwave;
        if (pad.buttons & (1u << SDL_GAMEPAD_BUTTON_WEST)) b |= InputSnapshot::kBtnDash;
        if (pad.buttons & (1u << SDL_GAMEPAD_BUTTON_NORTH)) b |= InputSnapshot::kBtnFlare;
        if (pad.buttons & (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) b |= InputSnapshot::kBtnWeaponSwitch;
        if (pad.buttons & (1u << SDL_GAMEPAD_BUTTON_START)) b |= InputSnapshot::kBtnToggleHud;
        if (pad.buttons & (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) b |= InputSnapshot::kBtnBerserk;
        input_.buttons_mask |= b;
    }
}

NativeSurfaceDesc SdlPlatformHost::native_surface() const noexcept {
    NativeSurfaceDesc desc;
    if (!window_) return desc;
    SDL_PropertiesID props = SDL_GetWindowProperties(static_cast<SDL_Window*>(window_));
#if defined(_WIN32)
    void* hwnd = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    void* hinst = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr);
    if (hwnd) {
        desc.kind = NativeSurfaceDesc::Kind::Win32;
        desc.surface = hwnd;
        desc.instance = hinst;
        desc.window_id = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(hwnd));
        return desc;
    }
#elif defined(__APPLE__)
    if (metal_view_) {
        void* layer = SDL_Metal_GetLayer(static_cast<SDL_MetalView>(metal_view_));
        if (layer) {
            desc.kind = NativeSurfaceDesc::Kind::MetalLayer;
            desc.metal_layer = layer;
            return desc;
        }
    }
#endif
    (void)props;
    void* x11_dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    const Sint64 x11_win = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    if (x11_dpy && x11_win != 0) {
        desc.kind = NativeSurfaceDesc::Kind::X11;
        desc.display = x11_dpy;
        desc.window_id = static_cast<uint64_t>(x11_win);
        return desc;
    }
    void* wl_dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
    void* wl_sfc = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    if (wl_dpy && wl_sfc) {
        desc.kind = NativeSurfaceDesc::Kind::Wayland;
        desc.display = wl_dpy;
        desc.surface = wl_sfc;
        return desc;
    }
    return desc;
}

bool SdlPlatformHost::poll_events() noexcept {
    if (!sdl_init_) return false;
    input_.viz_mode_key = -1;
    input_.look_dx = 0.0f;
    input_.look_dy = 0.0f;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) {
            quit_requested_ = true;
        } else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
            const SDL_Scancode sc = ev.key.scancode;
            if (sc == SDL_SCANCODE_ESCAPE) quit_requested_ = true;
            else if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_6) {
                input_.viz_mode_key = static_cast<int32_t>(sc - SDL_SCANCODE_1);
            }
        } else if (ev.type == SDL_EVENT_WINDOW_RESIZED && window_) {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(window_), &w, &h);
            if (w > 0 && h > 0) {
                cfg_.width = static_cast<uint32_t>(w);
                cfg_.height = static_cast<uint32_t>(h);
            }
        }
    }

    if (mouse_captured_ && window_) {
        float rdx = 0.0f, rdy = 0.0f;
        (void)SDL_GetRelativeMouseState(&rdx, &rdy);
        input_.look_dx += rdx * 0.0025f;
        input_.look_dy += rdy * 0.0025f;
    }

    int num_keys = 0;
    const bool* keys = SDL_GetKeyboardState(&num_keys);
    auto key_down = [&](SDL_Scancode sc) -> bool {
        return keys && static_cast<int>(sc) < num_keys && keys[sc];
    };
    input_.move_x = (key_down(SDL_SCANCODE_D) || key_down(SDL_SCANCODE_RIGHT) ? 1.0f : 0.0f) -
                    (key_down(SDL_SCANCODE_A) || key_down(SDL_SCANCODE_LEFT) ? 1.0f : 0.0f);
    input_.move_y = (key_down(SDL_SCANCODE_W) || key_down(SDL_SCANCODE_UP) ? 1.0f : 0.0f) -
                    (key_down(SDL_SCANCODE_S) || key_down(SDL_SCANCODE_DOWN) ? 1.0f : 0.0f);

    float mx = 0.0f, my = 0.0f;
    const SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
    if (cfg_.width > 0 && cfg_.height > 0) {
        input_.mouse_x = mx / static_cast<float>(cfg_.width);
        input_.mouse_y = my / static_cast<float>(cfg_.height);
    }

    uint32_t btns = 0;
    if (mb & SDL_BUTTON_LMASK) btns |= InputSnapshot::kBtnFire;
    if (mb & SDL_BUTTON_RMASK) btns |= InputSnapshot::kBtnShockwave;
    if (key_down(SDL_SCANCODE_SPACE)) btns |= InputSnapshot::kBtnDash;
    if (key_down(SDL_SCANCODE_LSHIFT) || key_down(SDL_SCANCODE_RSHIFT) ||
        key_down(SDL_SCANCODE_F) || key_down(SDL_SCANCODE_Q)) btns |= InputSnapshot::kBtnFlare;
    if (key_down(SDL_SCANCODE_E)) btns |= InputSnapshot::kBtnWeaponSwitch;
    if (key_down(SDL_SCANCODE_TAB) || key_down(SDL_SCANCODE_F1)) btns |= InputSnapshot::kBtnToggleHud;
    if (key_down(SDL_SCANCODE_B)) btns |= InputSnapshot::kBtnBerserk;

    input_.buttons_mask = btns;
    poll_gamepad();
    input_.pressed_mask = input_.buttons_mask & ~prev_buttons_;
    prev_buttons_ = input_.buttons_mask;
    return !quit_requested_;
}

void SdlPlatformHost::set_mouse_capture(bool enabled) noexcept {
    mouse_captured_ = enabled;
    if (window_) {
        SDL_SetWindowRelativeMouseMode(static_cast<SDL_Window*>(window_), enabled);
    }
}

VoidResult SdlPlatformHost::write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept {
    for (auto& kv : cloud_saves_) {
        if (kv.first == key) {
            kv.second.assign(data.begin(), data.end());
            return {};
        }
    }
    cloud_saves_.emplace_back(std::string(key), std::vector<std::byte>(data.begin(), data.end()));
    return {};
}

Result<std::vector<std::byte>> SdlPlatformHost::read_cloud_save(std::string_view key) noexcept {
    for (const auto& kv : cloud_saves_) {
        if (kv.first == key) return kv.second;
    }
    return make_error(ErrorCode::NotFound, "cloud save key not found");
}

#endif

} // namespace moonlite::platform
