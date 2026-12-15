#include "moonlite/platform/platform_host.hpp"

#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite::platform {

namespace {

std::string json_quote(std::string_view in) {
    std::string out = "\"";
    for (char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

} // namespace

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

void WebPlatformHost::post_host_message(std::string_view json) noexcept {
    const std::string payload(json);
    sent_messages_.push_back(payload);
#if defined(__EMSCRIPTEN__)
    EM_ASM({
        if (typeof window !== 'undefined' && window.parent && window.parent.postMessage) {
            try {
                window.parent.postMessage(JSON.parse(UTF8ToString($0)), '*');
            } catch (e) {}
        }
    }, payload.c_str());
#else
    (void)json;
#endif
}

uint32_t WebPlatformHost::send_request(std::string_view method, std::string_view params) noexcept {
    const uint32_t id = next_request_id_++;
    const std::string msg = HostProtocolV1::make_request(id, method, params, app_id_);
    post_host_message(msg);
    return id;
}

void WebPlatformHost::configure_protocol(std::string_view app_id, std::string_view session_id) noexcept {
    if (!app_id.empty()) app_id_ = std::string(app_id);
    if (!session_id.empty()) session_id_ = std::string(session_id);
}

void WebPlatformHost::send_host_hello() noexcept {
    post_host_message(HostProtocolV1::make_hello(app_id_, session_id_));
}

void WebPlatformHost::inject_host_message(std::string_view json) noexcept {
    auto env = HostProtocolV1::parse(json);
    if (!env) return;
    if (env->type == "response") {
        responses_.push_back(std::move(*env));
    }
}

bool WebPlatformHost::take_host_response(uint32_t id, HostProtocolEnvelope& out) noexcept {
    for (auto it = responses_.begin(); it != responses_.end(); ++it) {
        if (it->id == id) {
            out = std::move(*it);
            responses_.erase(it);
            return true;
        }
    }
    return false;
}

#if defined(__EMSCRIPTEN__)
EM_JS(void, ml_web_hook_input, (), {
    if (typeof window === 'undefined' || window.__mlInput) return;
    const st = { mx: 0.5, my: 0.5, keys: {}, btns: 0, viz: -1,
                 tmoveX: 0, tmoveY: 0, lookX: 0, lookY: 0 };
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
    // Touch virtual stick: left half = movement stick, right half = look drag.
    let stickId = null, stickOx = 0, stickOy = 0;
    let lookId = null, lookLx = 0, lookLy = 0;
    const canvasEl = document.querySelector('#canvas');
    if (canvasEl && canvasEl.style) canvasEl.style.touchAction = 'none';
    const halfW = () => (window.innerWidth || 640) * 0.5;
    window.addEventListener('pointerdown', (e) => {
        if (e.pointerType !== 'touch') return;
        if (e.clientX < halfW() && stickId === null) {
            stickId = e.pointerId; stickOx = e.clientX; stickOy = e.clientY;
        } else if (lookId === null) {
            lookId = e.pointerId; lookLx = e.clientX; lookLy = e.clientY;
        }
    });
    window.addEventListener('pointermove', (e) => {
        if (e.pointerId === stickId) {
            st.tmoveX = Math.max(-1, Math.min(1, (e.clientX - stickOx) / 64));
            st.tmoveY = -Math.max(-1, Math.min(1, (e.clientY - stickOy) / 64));
        } else if (e.pointerId === lookId) {
            st.lookX += (e.clientX - lookLx) * 0.02;
            st.lookY += (e.clientY - lookLy) * 0.02;
            lookLx = e.clientX; lookLy = e.clientY;
        }
    });
    const endTouch = (e) => {
        if (e.pointerId === stickId) { stickId = null; st.tmoveX = 0; st.tmoveY = 0; }
        if (e.pointerId === lookId) { lookId = null; }
    };
    window.addEventListener('pointerup', endTouch);
    window.addEventListener('pointercancel', endTouch);
    window.addEventListener('contextmenu', (e) => e.preventDefault());
});

EM_JS(int, ml_web_has_input, (), {
    return (typeof window !== 'undefined' && window.__mlInput) ? 1 : 0;
});
EM_JS(double, ml_web_mouse_x, (), { return window.__mlInput.mx; });
EM_JS(double, ml_web_mouse_y, (), { return window.__mlInput.my; });
EM_JS(int, ml_web_move_x, (), {
    const s = window.__mlInput;
    const k = s.keys;
    const kb = (k['KeyD'] || k['ArrowRight'] ? 1 : 0) - (k['KeyA'] || k['ArrowLeft'] ? 1 : 0);
    const v = kb + (s.tmoveX || 0);
    return Math.max(-1, Math.min(1, v));
});
EM_JS(int, ml_web_move_y, (), {
    const s = window.__mlInput;
    const k = s.keys;
    const kb = (k['KeyW'] || k['ArrowUp'] ? 1 : 0) - (k['KeyS'] || k['ArrowDown'] ? 1 : 0);
    const v = kb + (s.tmoveY || 0);
    return Math.max(-1, Math.min(1, v));
});
EM_JS(double, ml_web_look_x, (), {
    const s = window.__mlInput;
    const v = s.lookX || 0;
    s.lookX = 0;
    return v;
});
EM_JS(double, ml_web_look_y, (), {
    const s = window.__mlInput;
    const v = s.lookY || 0;
    s.lookY = 0;
    return v;
});
EM_JS(int, ml_web_gamepad_connected, (), {
    const pads = (typeof navigator !== 'undefined' && navigator.getGamepads) ? navigator.getGamepads() : null;
    if (!pads) return 0;
    for (const p of pads) if (p && p.connected) return 1;
    return 0;
});
EM_JS(double, ml_web_gamepad_axis, (int idx), {
    const pads = (typeof navigator !== 'undefined' && navigator.getGamepads) ? navigator.getGamepads() : null;
    if (!pads) return 0;
    for (const p of pads) {
        if (p && p.connected && p.axes && idx < p.axes.length) return p.axes[idx];
    }
    return 0;
});
EM_JS(int, ml_web_gamepad_buttons, (), {
    const pads = (typeof navigator !== 'undefined' && navigator.getGamepads) ? navigator.getGamepads() : null;
    if (!pads) return 0;
    for (const p of pads) {
        if (!p || !p.connected || !p.buttons) continue;
        let b = 0;
        for (let i = 0; i < 16 && i < p.buttons.length; ++i) {
            if (p.buttons[i] && p.buttons[i].pressed) b |= (1 << i);
        }
        return b;
    }
    return 0;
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
        input_.look_dx = static_cast<float>(ml_web_look_x());
        input_.look_dy = static_cast<float>(ml_web_look_y());
        input_.mouse_x = static_cast<float>(ml_web_mouse_x());
        input_.mouse_y = static_cast<float>(ml_web_mouse_y());
        uint32_t btns = static_cast<uint32_t>(ml_web_buttons());

        RawGamepadState pad{};
        if (ml_web_gamepad_connected() != 0) {
            pad.connected = true;
            for (int i = 0; i < 6; ++i) pad.axes[i] = static_cast<float>(ml_web_gamepad_axis(i));
            pad.buttons = static_cast<uint32_t>(ml_web_gamepad_buttons());
            auto deadzone = [](float v) { return std::fabs(v) < 0.15f ? 0.0f : v; };
            const float gx = deadzone(pad.axes[0]);
            const float gy = -deadzone(pad.axes[1]);
            if (std::fabs(gx) > std::fabs(input_.move_x)) input_.move_x = gx;
            if (std::fabs(gy) > std::fabs(input_.move_y)) input_.move_y = gy;
            input_.look_dx += deadzone(pad.axes[2]);
            input_.look_dy += -deadzone(pad.axes[3]);
            if (pad.buttons & (1u << 0)) btns |= InputSnapshot::kBtnFire;
            if (pad.buttons & (1u << 1)) btns |= InputSnapshot::kBtnShockwave;
            if (pad.buttons & (1u << 2)) btns |= InputSnapshot::kBtnDash;
            if (pad.buttons & (1u << 3)) btns |= InputSnapshot::kBtnFlare;
            if (pad.buttons & (1u << 4)) btns |= InputSnapshot::kBtnWeaponSwitch;
            if (pad.buttons & (1u << 9)) btns |= InputSnapshot::kBtnToggleHud;
            if (pad.buttons & (1u << 5)) btns |= InputSnapshot::kBtnBerserk;
        }
        gamepad_ = pad;
        input_.pressed_mask = btns & ~prev_buttons_;
        input_.buttons_mask = btns;
        input_.viz_mode_key = ml_web_viz_key();
        prev_buttons_ = btns;
    }
#endif
    return !quit_requested_;
}

void WebPlatformHost::on_graphics_reset(uint32_t new_generation) noexcept {
    const std::string params = "{\"generation\":" + std::to_string(new_generation) + "}";
    post_host_message(HostProtocolV1::make_event("host.graphicsReset", params, app_id_));
}

VoidResult WebPlatformHost::write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept {
    bool replaced = false;
    for (auto& kv : local_cache_) {
        if (kv.first == key) {
            kv.second.assign(data.begin(), data.end());
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        local_cache_.emplace_back(std::string(key), std::vector<std::byte>(data.begin(), data.end()));
    }
    const std::string params = "{\"key\":" + json_quote(key) +
                               ",\"data\":\"" + HostProtocolV1::base64_encode(data) + "\"}";
    (void)send_request("host.cloudSave.write", params);
    return {};
}

Result<std::vector<std::byte>> WebPlatformHost::read_cloud_save(std::string_view key) noexcept {
    for (const auto& kv : local_cache_) {
        if (kv.first == key) return kv.second;
    }
    const std::string params = "{\"key\":" + json_quote(key) + "}";
    (void)send_request("host.cloudSave.read", params);
    return make_error(ErrorCode::NotFound, "cloud save key missing");
}

VoidResult WebPlatformHost::submit_leaderboard(std::string_view board, int64_t score) noexcept {
    const std::string params = "{\"board\":" + json_quote(board) +
                               ",\"score\":" + std::to_string(score) + "}";
    (void)send_request("host.leaderboard.submit", params);
    return {};
}

Result<bool> WebPlatformHost::purchase_iap(std::string_view product_id) noexcept {
    const std::string params = "{\"product\":" + json_quote(product_id) + "}";
    (void)send_request("host.iap.purchase", params);
    return true;
}

VoidResult WebPlatformHost::send_multiplayer_message(std::string_view channel,
                                                     std::span<const std::byte> payload) noexcept {
    const std::string params = "{\"channel\":" + json_quote(channel) +
                               ",\"data\":\"" + HostProtocolV1::base64_encode(payload) + "\"}";
    (void)send_request("host.multiplayer.send", params);
    return {};
}

} // namespace moonlite::platform
