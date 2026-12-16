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

bool json_find_value_pos(std::string_view json, std::string_view key, size_t& out_pos) {
    std::string needle;
    needle.reserve(key.size() + 2);
    needle.push_back('"');
    needle.append(key);
    needle.push_back('"');
    size_t search = 0;
    while (true) {
        const size_t p = json.find(needle, search);
        if (p == std::string_view::npos) return false;
        size_t q = p + needle.size();
        while (q < json.size() && (json[q] == ' ' || json[q] == '\t' || json[q] == '\r' || json[q] == '\n')) ++q;
        if (q < json.size() && json[q] == ':') {
            ++q;
            while (q < json.size() && (json[q] == ' ' || json[q] == '\t' || json[q] == '\r' || json[q] == '\n')) ++q;
            out_pos = q;
            return true;
        }
        search = p + needle.size();
    }
}

bool json_get_string(std::string_view json, std::string_view key, std::string& out) {
    size_t p = 0;
    if (!json_find_value_pos(json, key, p) || p >= json.size() || json[p] != '"') return false;
    ++p;
    out.clear();
    while (p < json.size()) {
        const char c = json[p++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (p >= json.size()) return false;
        const char e = json[p++];
        switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(e); break;
        }
    }
    return false;
}

bool json_get_bool(std::string_view json, std::string_view key, bool& out) {
    size_t p = 0;
    if (!json_find_value_pos(json, key, p)) return false;
    if (json.substr(p, 4) == "true") { out = true; return true; }
    if (json.substr(p, 5) == "false") { out = false; return true; }
    return false;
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

uint32_t WebPlatformHost::send_request(std::string_view method, std::string_view params,
                                       std::string_view key) noexcept {
    const uint32_t id = next_request_id_++;
    const std::string msg = HostProtocolV1::make_request(id, method, params, app_id_);
    pending_requests_.push_back(PendingRequest{id, std::string(method), std::string(key)});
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

void WebPlatformHost::process_host_response(const HostProtocolEnvelope& env) noexcept {
    PendingRequest req{};
    bool matched = false;
    for (auto it = pending_requests_.begin(); it != pending_requests_.end(); ++it) {
        if (it->id == env.id) {
            req = *it;
            pending_requests_.erase(it);
            matched = true;
            break;
        }
    }
    if (!matched) return;
    if (req.method == "host.cloudSave.read") {
        if (!env.ok) return;
        std::string b64;
        if (!json_get_string(env.payload_json, "data", b64)) return;
        auto decoded = HostProtocolV1::base64_decode(b64);
        if (!decoded) return;
        bool replaced = false;
        for (auto& kv : local_cache_) {
            if (kv.first == req.key) {
                kv.second = std::move(*decoded);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            local_cache_.emplace_back(req.key, std::move(*decoded));
        }
    } else if (req.method == "host.iap.purchase") {
        bool purchased = env.ok;
        bool payload_purchased = false;
        if (json_get_bool(env.payload_json, "purchased", payload_purchased)) {
            purchased = purchased && payload_purchased;
        }
        bool replaced = false;
        for (auto& kv : iap_results_) {
            if (kv.first == req.key) {
                kv.second = purchased;
                replaced = true;
                break;
            }
        }
        if (!replaced) iap_results_.emplace_back(req.key, purchased);
    } else if (req.method == "host.leaderboard.submit") {
        last_leaderboard_ok_ = env.ok;
    }
}

void WebPlatformHost::inject_host_message(std::string_view json) noexcept {
    auto env = HostProtocolV1::parse(json);
    if (!env) return;
    ++host_messages_received_;
    if (env->type == "response") {
        process_host_response(*env);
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
EM_JS(void, ml_web_host_hook_inbox, (), {
    if (typeof window === 'undefined' || window.__mlHostHooked) return;
    window.__mlHostHooked = true;
    window.__mlHostInbox = [];
    window.addEventListener('message', (e) => {
        try {
            if (typeof e.data === 'string') {
                window.__mlHostInbox.push(e.data);
            } else if (e.data && typeof e.data === 'object') {
                window.__mlHostInbox.push(JSON.stringify(e.data));
            }
        } catch (err) {}
    });
});

EM_JS(int, ml_web_host_pop, (char* out, int cap), {
    const inbox = window.__mlHostInbox;
    if (!inbox || inbox.length === 0) return -1;
    const s = inbox.shift();
    const bytes = new TextEncoder().encode(s);
    const n = Math.min(bytes.length, cap);
    HEAPU8.set(bytes.subarray(0, n), out);
    return n;
});
#endif

void WebPlatformHost::poll_host_messages() noexcept {
#if defined(__EMSCRIPTEN__)
    ml_web_host_hook_inbox();
    for (int guard = 0; guard < 32; ++guard) {
        char buf[8192];
        const int n = ml_web_host_pop(buf, static_cast<int>(sizeof(buf)));
        if (n <= 0) break;
        inject_host_message(std::string_view(buf, static_cast<size_t>(n)));
    }
#endif
}

#if defined(__EMSCRIPTEN__)
EM_JS(void, ml_web_hook_input, (), {
    if (typeof window === 'undefined' || window.__mlInput) return;
    const st = { mx: 0.5, my: 0.5, keys: {}, btns: 0, latch: 0, viz: -1, capture: false,
                 tmoveX: 0, tmoveY: 0, lookX: 0, lookY: 0 };
    window.__mlInput = st;
    window.addEventListener('keydown', (e) => {
        st.keys[e.code] = true;
        if (!e.repeat) {
            if (e.code === 'Space') st.latch |= (1 << 2);
            if (e.code === 'ShiftLeft' || e.code === 'ShiftRight') st.latch |= (1 << 3);
            if (e.code === 'KeyF' || e.code === 'KeyQ') st.latch |= (1 << 3);
            if (e.code === 'KeyE') st.latch |= (1 << 4);
            if (e.code === 'Tab' || e.code === 'F1') st.latch |= (1 << 5);
            if (e.code === 'KeyB') st.latch |= (1 << 6);
        }
        if (e.code >= 'Digit1' && e.code <= 'Digit6') st.viz = parseInt(e.code.charAt(5), 10) - 1;
        if (e.code === 'Space' || e.code === 'Tab') e.preventDefault();
    });
    window.addEventListener('keyup', (e) => { st.keys[e.code] = false; });
    window.addEventListener('blur', () => { st.keys = {}; st.btns = 0; st.latch = 0; });
    window.addEventListener('mousemove', (e) => {
        if (st.capture) {
            const dx = e.movementX || 0;
            const dy = e.movementY || 0;
            st.lookX += Math.max(-400, Math.min(400, dx)) * 0.0025;
            st.lookY += Math.max(-400, Math.min(400, dy)) * 0.0025;
        }
        const c = document.querySelector('#canvas');
        if (c) {
            const r = c.getBoundingClientRect();
            st.mx = Math.max(0, Math.min(1, (e.clientX - r.left) / Math.max(1, r.width)));
            st.my = Math.max(0, Math.min(1, (e.clientY - r.top) / Math.max(1, r.height)));
        }
    });
    window.addEventListener('mousedown', (e) => {
        // DOM chrome (HUD buttons, title-screen language switch, overlays) must not leak into the
        // game's primary/secondary mouse input; only clicks on the game canvas drive gameplay.
        const c = document.querySelector('#canvas');
        if (!c || (e.target !== c && !(c.contains && c.contains(e.target)))) return;
        if (st.capture) {
            if (c && document.pointerLockElement !== c && c.requestPointerLock) {
                try { c.requestPointerLock(); } catch (err) {}
            }
        }
        if (e.button === 0) { st.btns |= 1; st.latch |= 1; }
        if (e.button === 2) { st.btns |= 2; st.latch |= 2; }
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
        const canvasTarget = document.querySelector('#canvas');
        if (!canvasTarget || (e.target !== canvasTarget && !(canvasTarget.contains && canvasTarget.contains(e.target)))) return;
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

EM_JS(void, ml_web_set_mouse_capture, (int on), {
    if (typeof window === 'undefined' || !window.__mlInput) return;
    const st = window.__mlInput;
    st.capture = !!on;
    const c = document.querySelector('#canvas');
    if (c && c.style) c.style.cursor = st.capture ? 'none' : 'auto';
    if (st.capture) {
        if (c && document.pointerLockElement !== c && c.requestPointerLock) {
            try {
                const p = c.requestPointerLock();
                if (p && p.catch) p.catch(function() {});
            } catch (err) {}
        }
    } else if (document.pointerLockElement && document.exitPointerLock) {
        try { document.exitPointerLock(); } catch (err) {}
    }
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
    let b = s.btns | (s.latch || 0);
    s.latch = 0;
    if (k['Space']) b |= (1 << 2);
    if (k['ShiftLeft'] || k['ShiftRight'] || k['KeyF'] || k['KeyQ']) b |= (1 << 3);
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
    poll_host_messages();
    if (!web_input_hooked_) {
        web_input_hooked_ = true;
        ml_web_hook_input();
    }
    if (has_pending_mouse_capture_) {
        has_pending_mouse_capture_ = false;
        ml_web_set_mouse_capture(pending_mouse_capture_ ? 1 : 0);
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

void WebPlatformHost::set_mouse_capture(bool enabled) noexcept {
#if defined(__EMSCRIPTEN__)
    if (web_input_hooked_) {
        ml_web_set_mouse_capture(enabled ? 1 : 0);
    } else {
        pending_mouse_capture_ = enabled;
        has_pending_mouse_capture_ = true;
    }
#else
    (void)enabled;
#endif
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
    (void)send_request("host.cloudSave.read", params, key);
    return make_error(ErrorCode::NotFound, "cloud save key missing (async host response pending)");
}

VoidResult WebPlatformHost::submit_leaderboard(std::string_view board, int64_t score) noexcept {
    const std::string params = "{\"board\":" + json_quote(board) +
                               ",\"score\":" + std::to_string(score) + "}";
    (void)send_request("host.leaderboard.submit", params);
    return {};
}

Result<bool> WebPlatformHost::purchase_iap(std::string_view product_id) noexcept {
    for (const auto& kv : iap_results_) {
        if (kv.first == product_id) return kv.second;
    }
    const std::string params = "{\"product\":" + json_quote(product_id) + "}";
    (void)send_request("host.iap.purchase", params, product_id);
    // Purchase result arrives asynchronously from the storefront host; until the response
    // is delivered, report false instead of optimistically approving the purchase.
    return false;
}

VoidResult WebPlatformHost::send_multiplayer_message(std::string_view channel,
                                                     std::span<const std::byte> payload) noexcept {
    const std::string params = "{\"channel\":" + json_quote(channel) +
                               ",\"data\":\"" + HostProtocolV1::base64_encode(payload) + "\"}";
    (void)send_request("host.multiplayer.send", params);
    return {};
}

} // namespace moonlite::platform
