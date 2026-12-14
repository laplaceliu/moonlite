#include "moonlite/platform/platform_host.hpp"

#if MOONLITE_ENABLE_SDL3
#include <SDL3/SDL.h>
#endif

namespace moonlite::platform {

#if MOONLITE_ENABLE_SDL3

SdlPlatformHost::SdlPlatformHost(ViewportConfig cfg) noexcept : cfg_(cfg) {}

SdlPlatformHost::~SdlPlatformHost() noexcept {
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
    return {};
}

NativeSurfaceDesc SdlPlatformHost::native_surface() const noexcept {
    NativeSurfaceDesc desc;
    if (!window_) return desc;
    SDL_PropertiesID props = SDL_GetWindowProperties(static_cast<SDL_Window*>(window_));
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
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) {
            quit_requested_ = true;
        } else if (ev.type == SDL_EVENT_WINDOW_RESIZED && window_) {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(window_), &w, &h);
            if (w > 0 && h > 0) {
                cfg_.width = static_cast<uint32_t>(w);
                cfg_.height = static_cast<uint32_t>(h);
            }
        }
    }
    return !quit_requested_;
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
