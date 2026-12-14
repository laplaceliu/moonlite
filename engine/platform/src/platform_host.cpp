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

#if defined(__EMSCRIPTEN__)
EM_JS(void, ml_web_hook_input, (), {
    if (typeof window === 'undefined' || window.__mlInput) return;
    const st = { mx: 0.5, my: 0.5, keys: {}, btns: 0, viz: -1 };
    window.__mlInput = st;
    window.addEventListener('keydown', (e) => {
        st.keys[e.code] = true;
        if (e.code >= 'Digit1' && e.code <= 'Digit6') st.viz = parseInt(e.code.charAt(5), 10) - 1;
        if (e.code === 'Space' || e.code === 'Tab') e.preventDefault();
    });
    window.addEventListener('keyup', (e) => { st.keys[e.code] = false; });
    window.addEventListener('mousemove', (e) => {
        const c = document.querySelector('#canvas');
        if (c) {
            const r = c.getBoundingClientRect();
            st.mx = Math.max(0, Math.min(1, (e.clientX - r.left) / Math.max(1, r.width)));
            st.my = Math.max(0, Math.min(1, (e.clientY - r.top) / Math.max(1, r.height)));
        }
    });
    window.addEventListener('mousedown', (e) => {
        if (e.button === 0) st.btns |= 1;
        if (e.button === 2) st.btns |= 2;
    });
    window.addEventListener('mouseup', (e) => {
        if (e.button === 0) st.btns &= ~1;
        if (e.button === 2) st.btns &= ~2;
    });
    window.addEventListener('contextmenu', (e) => e.preventDefault());
});

EM_JS(int, ml_web_has_input, (), {
    return (typeof window !== 'undefined' && window.__mlInput) ? 1 : 0;
});
EM_JS(double, ml_web_mouse_x, (), { return window.__mlInput.mx; });
EM_JS(double, ml_web_mouse_y, (), { return window.__mlInput.my; });
EM_JS(int, ml_web_move_x, (), {
    const k = window.__mlInput.keys;
    return (k['KeyD'] || k['ArrowRight'] ? 1 : 0) - (k['KeyA'] || k['ArrowLeft'] ? 1 : 0);
});
EM_JS(int, ml_web_move_y, (), {
    const k = window.__mlInput.keys;
    return (k['KeyW'] || k['ArrowUp'] ? 1 : 0) - (k['KeyS'] || k['ArrowDown'] ? 1 : 0);
});
EM_JS(int, ml_web_buttons, (), {
    const s = window.__mlInput;
    const k = s.keys;
    let b = s.btns;
    if (k['Space']) b |= (1 << 2);
    if (k['KeyF'] || k['KeyQ']) b |= (1 << 3);
    if (k['KeyE']) b |= (1 << 4);
    if (k['Tab'] || k['F1']) b |= (1 << 5);
    if (k['KeyB']) b |= (1 << 6);
    return b;
});
EM_JS(int, ml_web_viz_key, (), {
    const v = window.__mlInput.viz;
    window.__mlInput.viz = -1;
    return v;
});
#endif

bool WebPlatformHost::poll_events() noexcept {
#if defined(__EMSCRIPTEN__)
    if (!web_input_hooked_) {
        web_input_hooked_ = true;
        ml_web_hook_input();
    }
    if (ml_web_has_input()) {
        input_.move_x = static_cast<float>(ml_web_move_x());
        input_.move_y = static_cast<float>(ml_web_move_y());
        input_.mouse_x = static_cast<float>(ml_web_mouse_x());
        input_.mouse_y = static_cast<float>(ml_web_mouse_y());
        const uint32_t btns = static_cast<uint32_t>(ml_web_buttons());
        input_.pressed_mask = btns & ~prev_buttons_;
        input_.buttons_mask = btns;
        input_.viz_mode_key = ml_web_viz_key();
        prev_buttons_ = btns;
    }
#endif
    return !quit_requested_;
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
