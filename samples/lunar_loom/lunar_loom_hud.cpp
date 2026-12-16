#include "lunar_loom_game.hpp"

#include "lunar_loom_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite::lunar_loom {

using namespace detail;

namespace {

// queue_ui_text anchors TTF lines by the visual top edge (it adds the font ascent internally),
// so top-anchored HUD rows can pass y_top directly.
constexpr float kUiAscent = 0.0f;

inline void draw_text_top(render::ForwardPlusRenderer& ren, float x, float y_top, float scale,
                          std::string_view text, float r, float g, float b, float a) noexcept {
    ren.queue_ui_text(x, y_top + kUiAscent * scale, scale, text, r, g, b, a);
}

float estimate_text_width(std::string_view text, float scale) noexcept {
    float w = 0.0f;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80u) {
            if (c == ' ') w += 8.5f * scale;
            else if (c == 'i' || c == 'l' || c == 'I' || c == '.' || c == ',' || c == ':' || c == '\'') w += 8.0f * scale;
            else if (c >= 'A' && c <= 'Z') w += 18.0f * scale;
            else w += 15.0f * scale;
            ++i;
        } else if ((c & 0xE0u) == 0xC0u) {
            w += 18.0f * scale;
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u) {
            w += 28.0f * scale;
            i += 3;
        } else {
            w += 28.0f * scale;
            i += 4;
        }
    }
    return w;
}

} // namespace

void LunarLoomGame::draw_bar(float x, float y, float w, float h, float fill, const Vec3& fill_color,
                             float r_bg, float g_bg, float b_bg, float a_bg) noexcept {
    auto& ren = engine_.renderer();
    ren.queue_ui_rect(x - 1.0f, y - 1.0f, w + 2.0f, h + 2.0f, 0.01f, 0.015f, 0.03f, 0.86f);
    ren.queue_ui_rect(x, y, w, h, r_bg, g_bg, b_bg, a_bg);
    const float f = std::clamp(fill, 0.0f, 1.0f);
    if (f > 0.001f) {
        ren.queue_ui_rect(x, y, w * f, h, fill_color.x, fill_color.y, fill_color.z, 1.0f);
        ren.queue_ui_rect(x, y, w * f, std::max(1.0f, h * 0.32f),
                          std::min(1.0f, fill_color.x * 1.12f + 0.08f),
                          std::min(1.0f, fill_color.y * 1.12f + 0.08f),
                          std::min(1.0f, fill_color.z * 1.12f + 0.08f), 0.62f);
    }
}

void LunarLoomGame::draw_banner() noexcept {
    auto& ren = engine_.renderer();
    const RoundConfig& cfg = round_config();
    float alpha = 1.0f;
    if (phase_ == Phase::Intro || phase_ == Phase::RoundClear) {
        const float t = clamp01(round_banner_t_ / std::max(0.2f, round_banner_duration_));
        const float fade_in = clamp01(t / 0.14f);
        const float fade_out = clamp01((1.0f - t) / 0.22f);
        alpha = smooth01(fade_in) * smooth01(fade_out);
        if (alpha <= 0.005f) return;

        const float rise = (1.0f - smooth01(fade_in)) * 18.0f;

        // Soft dark ribbon behind the heading.
        ren.queue_ui_rect(0.0f, 226.0f, kScreenW, 256.0f, 0.006f, 0.010f, 0.030f, 0.78f * alpha);
        ren.queue_ui_rect(420.0f, 226.0f, 440.0f, 1.0f, 0.95f, 0.74f, 0.38f, 0.55f * alpha);
        ren.queue_ui_rect(420.0f, 482.0f, 440.0f, 1.0f, 0.45f, 0.72f, 0.95f, 0.40f * alpha);

        if (phase_ == Phase::Intro) {
            char line_a[96];
            std::snprintf(line_a, sizeof(line_a), "%s  ·  %s  /  %s", cfg.chapter_zh, cfg.title_zh, cfg.title_en);
            const float wa = estimate_text_width(line_a, 1.0f);
            draw_text_top(ren, 640.0f - wa * 0.5f, 244.0f - rise, 1.0f, line_a, 1.0f, 0.84f, 0.52f, alpha);

            const float wt = estimate_text_width(cfg.title_zh, 2.75f);
            draw_text_top(ren, 640.0f - wt * 0.5f, 278.0f - rise, 2.75f, cfg.title_zh, 1.0f, 0.95f, 0.84f, alpha);
            // Thin glowing rule between the title and the tagline.
            ren.queue_ui_rect(500.0f, 368.0f, 280.0f, 1.0f, 1.0f, 0.82f, 0.48f, 0.48f * alpha);

            const float wd = estimate_text_width(cfg.title_en, 0.95f);
            draw_text_top(ren, 640.0f - wd * 0.5f, 378.0f - rise, 0.95f, cfg.title_en, 0.62f, 0.86f, 1.0f, alpha);

            const float wl = estimate_text_width(cfg.tagline_zh, 0.78f);
            draw_text_top(ren, 640.0f - wl * 0.5f, 412.0f - rise, 0.78f, cfg.tagline_zh, 0.86f, 0.90f, 0.98f, alpha * 0.92f);

            char line_b[96];
            std::snprintf(line_b, sizeof(line_b), "目标  净化 %.0f%% 镜面  ·  TARGET %.0f%%",
                          cfg.target_ratio * 100.0f, cfg.target_ratio * 100.0f);
            const float wb = estimate_text_width(line_b, 0.70f);
            draw_text_top(ren, 640.0f - wb * 0.5f, 446.0f, 0.70f, line_b, 0.55f, 0.92f, 1.0f, 0.88f * alpha);
        } else {
            const char* title = "织章完成";
            const float wt = estimate_text_width(title, 2.4f);
            draw_text_top(ren, 640.0f - wt * 0.5f, 260.0f - rise, 2.4f, title, 1.0f, 0.86f, 0.54f, alpha);
            const char* en = (round_ + 1 < kTotalRounds) ? "CONSTELLATION RESTORED" : "THE ECLIPSE IS SEALED";
            const float we = estimate_text_width(en, 0.92f);
            draw_text_top(ren, 640.0f - we * 0.5f, 338.0f, 0.92f, en, 0.62f, 0.88f, 1.0f, alpha);

            char bonus_line[64];
            std::snprintf(bonus_line, sizeof(bonus_line), "织章馈赠  +%u", round_bonus_);
            const float wbl = estimate_text_width(bonus_line, 1.04f);
            draw_text_top(ren, 640.0f - wbl * 0.5f, 378.0f, 1.04f, bonus_line, 1.0f, 0.94f, 0.78f, alpha);

            char next_line[96];
            if (round_ + 1 < kTotalRounds) {
                std::snprintf(next_line, sizeof(next_line), "下一章  净化 %.0f%% 镜面", round_ == 0 ? 55.0f : 70.0f);
            } else {
                std::snprintf(next_line, sizeof(next_line), "月蚀退散 · 星轨重燃");
            }
            const float wn = estimate_text_width(next_line, 0.72f);
            draw_text_top(ren, 640.0f - wn * 0.5f, 424.0f, 0.72f, next_line, 0.74f, 0.88f, 0.98f, 0.85f * alpha);
        }
    }
}

void LunarLoomGame::draw_hud(const platform::InputSnapshot& in) noexcept {
    if (phase_ == Phase::Attract || phase_ == Phase::Victory || phase_ == Phase::GameOver) {
        return;
    }
    auto& ren = engine_.renderer();
    const RoundConfig& cfg = round_config();

    // ---- Top-left: chapter + purification objective ----
    ren.queue_ui_rect(18.0f, 52.0f, 360.0f, 90.0f, 0.016f, 0.022f, 0.050f, 0.93f);
    ren.queue_ui_rect(18.0f, 52.0f, 3.0f, 90.0f, 1.0f, 0.78f, 0.42f, 0.92f);
    ren.queue_ui_rect(18.0f, 52.0f, 360.0f, 1.0f, 0.55f, 0.70f, 0.95f, 0.24f);

    char line[128];
    std::snprintf(line, sizeof(line), "%s · %s  %s", cfg.chapter_zh, cfg.title_zh, cfg.title_en);
    draw_text_top(ren, 34.0f, 58.0f, 0.82f, line, 1.0f, 0.86f, 0.56f, 1.0f);

    const float cur_ratio = tiles_total_ > 0 ? static_cast<float>(tiles_purified_) / static_cast<float>(tiles_total_) : 0.0f;
    const float target = cfg.target_ratio;
    std::snprintf(line, sizeof(line), "镜面净化  %.0f%% / 目标 %.0f%%", cur_ratio * 100.0f, target * 100.0f);
    draw_text_top(ren, 34.0f, 84.0f, 0.74f, line, 0.86f, 0.92f, 1.0f, 1.0f);

    const float target_progress = (target > 0.001f) ? (cur_ratio / target) : 0.0f;
    const float bar_fill = std::min(1.0f, target_progress);
    draw_bar(34.0f, 114.0f, 326.0f, 11.0f, bar_fill, Vec3{1.0f, 0.80f, 0.44f}, 0.07f, 0.09f, 0.16f, 0.92f);
    if (bar_fill > 0.005f && bar_fill < 0.995f) {
        ren.queue_ui_rect(34.0f + 326.0f * bar_fill - 1.0f, 111.0f, 2.5f, 17.0f, 1.0f, 0.96f, 0.86f, 0.95f);
    }

    // ---- Top-right: score & combo ----
    ren.queue_ui_rect(906.0f, 52.0f, 356.0f, 90.0f, 0.016f, 0.022f, 0.050f, 0.93f);
    ren.queue_ui_rect(1259.0f, 52.0f, 3.0f, 90.0f, 0.45f, 0.80f, 1.0f, 0.88f);
    ren.queue_ui_rect(906.0f, 52.0f, 356.0f, 1.0f, 0.55f, 0.70f, 0.95f, 0.24f);

    draw_text_top(ren, 924.0f, 58.0f, 0.72f, "织绩  SCORE", 0.72f, 0.84f, 0.96f, 0.92f);
    std::snprintf(line, sizeof(line), "%07u", score_);
    draw_text_top(ren, 922.0f, 81.0f, 1.34f, line, 1.0f, 0.94f, 0.82f, 1.0f);

    const bool hot_combo = combo_ > 1 && combo_timer_ > 0.0f;
    const Vec3 combo_col = hot_combo ? Vec3{1.0f, 0.76f, 0.34f} : Vec3{0.58f, 0.66f, 0.80f};
    draw_text_top(ren, 1150.0f, 58.0f, 0.68f, "连织  COMBO", 0.72f, 0.84f, 0.96f, 0.88f);
    std::snprintf(line, sizeof(line), "×%d", std::max(combo_, 1));
    const float combo_pulse = 1.0f + combo_flash_ * 0.22f;
    draw_text_top(ren, 1148.0f, 80.0f, 1.18f * combo_pulse, line, combo_col.x, combo_col.y, combo_col.z, 1.0f);
    draw_bar(950.0f, 130.0f, 286.0f, 5.0f, combo_timer_ / 8.0f, hot_combo ? Vec3{1.0f, 0.72f, 0.32f} : Vec3{0.45f, 0.5f, 0.62f},
             0.05f, 0.07f, 0.13f, 0.9f);

    // ---- Boss health bar ----
    Enemy* boss = (phase_ == Phase::Playing) ? find_boss() : nullptr;
    if (round_ == 2 && boss && boss->active) {
        ren.queue_ui_rect(402.0f, 54.0f, 476.0f, 60.0f, 0.03f, 0.014f, 0.045f, 0.92f);
        ren.queue_ui_rect(402.0f, 54.0f, 476.0f, 1.0f, 1.0f, 0.36f, 0.74f, 0.75f);
        draw_text_top(ren, 422.0f, 60.0f, 0.74f, "蚀月君主  ECLIPSE SOVEREIGN", 1.0f, 0.66f, 0.88f, 1.0f);
        float boss_fill = boss->max_hp > 0.01f ? (boss->hp / boss->max_hp) : 0.0f;
        if (boss->spawn_t > 0.0f) boss_fill = 0.0f;
        draw_bar(422.0f, 89.0f, 436.0f, 11.0f, boss_fill, Vec3{1.0f, 0.28f, 0.66f}, 0.10f, 0.045f, 0.12f, 0.95f);
        if (boss->spawn_t > 0.0f) {
            draw_text_top(ren, 786.0f, 62.0f, 0.62f, "正在降临", 1.0f, 0.78f, 0.9f, 0.9f);
        }
    }

    // ---- Bottom-left: weaver vitality ----
    ren.queue_ui_rect(18.0f, 620.0f, 344.0f, 82.0f, 0.016f, 0.022f, 0.050f, 0.93f);
    ren.queue_ui_rect(18.0f, 620.0f, 3.0f, 82.0f, 1.0f, 0.78f, 0.42f, 0.90f);
    draw_text_top(ren, 34.0f, 627.0f, 0.70f, "织光者  WEAVER", 0.86f, 0.90f, 0.98f, 0.92f);
    const float hp_frac = hp_ / kMaxHp;
    const Vec3 hp_col = hp_frac > 0.5f ? Vec3{1.0f, 0.82f, 0.48f} : (hp_frac > 0.25f ? Vec3{1.0f, 0.58f, 0.32f} : Vec3{1.0f, 0.30f, 0.36f});
    draw_bar(34.0f, 668.0f, 240.0f, 11.0f, hp_frac, hp_col, 0.08f, 0.07f, 0.12f, 0.94f);
    std::snprintf(line, sizeof(line), "%d", static_cast<int>(std::ceil(std::max(0.0f, hp_))));
    draw_text_top(ren, 290.0f, 657.0f, 0.84f, line, hp_col.x, hp_col.y, hp_col.z, 1.0f);

    // ---- Bottom-center: loom energy + abilities ----
    ren.queue_ui_rect(398.0f, 620.0f, 478.0f, 82.0f, 0.016f, 0.022f, 0.050f, 0.93f);
    ren.queue_ui_rect(398.0f, 620.0f, 478.0f, 1.0f, 0.45f, 0.70f, 0.95f, 0.20f);
    draw_text_top(ren, 416.0f, 626.0f, 0.68f, "织线能量  LOOM", 0.66f, 0.88f, 0.98f, 0.92f);
    const float energy_frac = energy_ / kMaxEnergy;
    const bool low_energy = energy_ < 26.0f || energy_warn_t_ > 0.0f;
    const float low_blink = 0.65f + 0.35f * std::sin(overall_clock_ * 16.0f);
    const Vec3 en_col = low_energy ? Vec3{1.0f, 0.52f, 0.30f} : Vec3{0.42f, 0.86f, 1.0f};
    draw_bar(416.0f, 650.0f, 442.0f, 8.0f, energy_frac, low_energy ? en_col * (0.7f + 0.3f * low_blink) : en_col,
             0.06f, 0.09f, 0.15f, 0.94f);

    const float dash_ready = 1.0f - clamp01(dash_cd_ / kDashCooldown);
    const float pulse_ready = 1.0f - clamp01(pulse_cd_ / kPulseCooldown);
    const Vec3 dash_col = (dash_cd_ <= 0.01f) ? Vec3{0.66f, 0.92f, 1.0f} : Vec3{0.52f, 0.62f, 0.74f};
    const Vec3 pulse_col = (pulse_cd_ <= 0.01f) ? Vec3{1.0f, 0.84f, 0.56f} : Vec3{0.52f, 0.62f, 0.74f};
    draw_text_top(ren, 416.0f, 665.0f, 0.63f, "空格 · 星移  DASH", dash_col.x, dash_col.y, dash_col.z,
                      dash_cd_ <= 0.01f ? 0.98f : 0.72f);
    draw_text_top(ren, 640.0f, 665.0f, 0.63f, "右键 · 灵爆  PULSE", pulse_col.x, pulse_col.y, pulse_col.z,
                      pulse_cd_ <= 0.01f ? 0.98f : 0.72f);
    draw_bar(416.0f, 690.0f, 204.0f, 4.0f, dash_ready, Vec3{0.42f, 0.82f, 1.0f}, 0.06f, 0.08f, 0.14f, 0.9f);
    draw_bar(640.0f, 690.0f, 204.0f, 4.0f, pulse_ready, Vec3{1.0f, 0.78f, 0.44f}, 0.06f, 0.08f, 0.14f, 0.9f);

    // ---- Bottom-right: compact controls + engine telemetry ----
    ren.queue_ui_rect(890.0f, 620.0f, 372.0f, 82.0f, 0.016f, 0.022f, 0.050f, 0.88f);
    draw_text_top(ren, 904.0f, 626.0f, 0.62f, "WASD 移动 · 左键 织线 · 松开 收线", 0.80f, 0.87f, 0.96f, 0.88f);
    draw_text_top(ren, 904.0f, 649.0f, 0.62f, "回到光线上闭合回路 · 净化镜面", 0.80f, 0.87f, 0.96f, 0.82f);
    const uint32_t frame_draws = static_cast<uint32_t>(engine_.rhi().stats().draw_calls_this_frame);
    std::snprintf(line, sizeof(line), "MOONLITE WEBGPU · %.0f FPS · %u DRAWS", fps_smooth_, frame_draws);
    draw_text_top(ren, 904.0f, 675.0f, 0.54f, line, 0.45f, 0.66f, 0.80f, 0.76f);

    // ---- Contextual weave prompt for the opening moments ----
    if (round_ == 0 && loops_closed_ == 0 && phase_ == Phase::Playing) {
        const float a = 0.62f + 0.28f * std::sin(overall_clock_ * 2.6f);
        const char* hint = "按住左键织线  ·  绕一圈回到光线上闭合回路";
        const float w = estimate_text_width(hint, 0.78f);
        ren.queue_ui_rect(640.0f - w * 0.5f - 16.0f, 580.0f, w + 32.0f, 32.0f, 0.02f, 0.03f, 0.065f, 0.86f);
        draw_text_top(ren, 640.0f - w * 0.5f, 586.0f, 0.78f, hint, 1.0f, 0.92f, 0.76f, a);
    }

    // ---- Sever / low-energy callouts ----
    if (sever_ui_t_ > 0.0f) {
        const float a = clamp01(sever_ui_t_ / 0.6f);
        const char* msg = "织线断裂";
        const float w = estimate_text_width(msg, 1.02f);
        draw_text_top(ren, 640.0f - w * 0.5f, 540.0f, 1.02f, msg, 1.0f, 0.42f, 0.56f, a);
    } else if (low_energy && phase_ == Phase::Playing) {
        const float a = clamp01(energy_warn_t_ / 0.5f) * 0.85f;
        if (a > 0.02f) {
            const char* msg = "织线能量不足";
            const float w = estimate_text_width(msg, 0.88f);
            draw_text_top(ren, 640.0f - w * 0.5f, 544.0f, 0.88f, msg, 1.0f, 0.62f, 0.42f, a);
        }
    }

    // ---- Floating score / event texts ----
    for (const auto& ft : float_texts_) {
        const float p = clamp01(ft.age / std::max(0.05f, ft.life));
        float sx = 0.0f, sy = 0.0f;
        project_to_screen({ft.world.x, ft.world.y + 1.15f * ease_out_cubic(p), ft.world.z}, sx, sy);
        const float a = (1.0f - p) * (1.0f - p);
        const float sc = ft.scale * (0.86f + 0.20f * ease_out_cubic(std::min(1.0f, p * 3.2f)));
        const float w = estimate_text_width(ft.text, sc);
        draw_text_top(ren, sx - w * 0.5f, sy - 26.0f * sc, sc, ft.text, ft.r, ft.g, ft.b, a);
    }

    // ---- Damage / low health edge vignette ----
    float vig = damage_vignette_ * 0.55f;
    if (phase_ == Phase::Playing && hp_frac < 0.32f) {
        vig = std::max(vig, (0.28f + 0.14f * std::sin(overall_clock_ * 5.5f)) * (1.0f - hp_frac / 0.32f));
    }
    if (vig > 0.01f) {
        const float r = 0.72f, g = 0.08f, b = 0.14f;
        ren.queue_ui_rect(0.0f, 0.0f, kScreenW, 44.0f, r, g, b, vig * 0.55f);
        ren.queue_ui_rect(0.0f, kScreenH - 44.0f, kScreenW, 44.0f, r, g, b, vig * 0.55f);
        ren.queue_ui_rect(0.0f, 0.0f, 46.0f, kScreenH, r, g, b, vig * 0.46f);
        ren.queue_ui_rect(kScreenW - 46.0f, 0.0f, 46.0f, kScreenH, r, g, b, vig * 0.46f);
    }

    draw_banner();
}

// ======================= Main frame entry =======================

void LunarLoomGame::update_and_render(float real_dt_seconds, const platform::InputSnapshot& host_input) noexcept {
    poll_js_requests();
    const float real_dt = std::clamp(real_dt_seconds, 0.0005f, 0.05f);
    last_dt_ = real_dt;
    overall_clock_ += real_dt;
    ++frame_counter_;
    fps_smooth_ = fps_smooth_ * 0.92f + (1.0f / std::max(0.001f, real_dt)) * 0.08f;
    if (fps_smooth_ > 240.0f) fps_smooth_ = 240.0f;

    bool paused = false;
#if defined(__EMSCRIPTEN__)
    if (!headless_selftest_ && phase_ != Phase::Attract) {
        paused = EM_ASM_INT({
            if (typeof window === 'undefined') return 0;
            return (window.__lunarPaused) ? 1 : 0;
        }) != 0;
    }
#endif
    if (paused) {
        return;
    }
    if (phase_ == Phase::Attract) {
        update_attract(real_dt);
        last_game_dt_ = real_dt;
    } else if (phase_ == Phase::Intro) {
        phase_timer_ -= real_dt;
        last_game_dt_ = real_dt;
        if (phase_timer_ <= 0.0f) {
            spawn_round_actors();
        }
    } else if (phase_ == Phase::Playing) {
        run_time_ += real_dt;
        const float scale = (slowmo_timer_ > 0.0f) ? slowmo_ : 1.0f;
        if (slowmo_timer_ > 0.0f) {
            slowmo_timer_ -= real_dt;
            if (slowmo_timer_ <= 0.0f) slowmo_ = 1.0f;
        }
        last_game_dt_ = real_dt * scale;
        const platform::InputSnapshot in = auto_pilot_ ? compute_autopilot_input() : host_input;
        update_playing(last_game_dt_, in);
    } else if (phase_ == Phase::RoundClear) {
        phase_timer_ -= real_dt;
        if (slowmo_timer_ > 0.0f) {
            slowmo_timer_ -= real_dt;
            if (slowmo_timer_ <= 0.0f) slowmo_ = 1.0f;
        }
        last_game_dt_ = real_dt * std::clamp(slowmo_, 0.35f, 1.0f);
        if (phase_timer_ <= 0.0f) {
            if (round_ + 1 < kTotalRounds) {
                begin_round(round_ + 1);
            } else {
                trigger_victory();
            }
        }
    } else if (phase_ == Phase::Victory) {
        last_game_dt_ = real_dt;
        if (slowmo_timer_ > 0.0f) {
            slowmo_timer_ -= real_dt;
            if (slowmo_timer_ <= 0.0f) slowmo_ = 1.0f;
        }
        attract_pulse_t_ -= real_dt;
        if (attract_pulse_t_ <= 0.0f) {
            attract_pulse_t_ = 0.42f;
            const int total = static_cast<int>(tiles_.size());
            const int idx = std::min(total - 1, static_cast<int>(rand01() * static_cast<float>(total)));
            if (idx >= 0) {
                Tile& t = tiles_[static_cast<size_t>(idx)];
                t.pulse = 0.70f;
                engine_.renderer().particles().emit_burst({t.center.x, 0.45f, t.center.z}, 3u,
                                                          (t.variant ? Vec3{0.55f, 1.85f, 2.4f} : Vec3{2.5f, 1.7f, 0.72f}),
                                                          0.8f, 3.0f, 0.085f, 0.8f);
            }
            const float ang = rand01() * 6.2831853f;
            emit_ring({std::cos(ang) * 7.0f, 0.32f, std::sin(ang) * 7.0f}, 0.6f, 4.8f, 1.1f,
                      (rand01() < 0.5f) ? Vec3{1.0f, 0.8f, 0.44f} : Vec3{0.45f, 0.82f, 1.0f}, 1.8f);
        }
    } else {
        // GameOver
        last_game_dt_ = real_dt * 0.6f;
        if (slowmo_timer_ > 0.0f) {
            slowmo_timer_ -= real_dt;
            if (slowmo_timer_ <= 0.0f) slowmo_ = 1.0f;
        }
    }

    // Drifting celestial dust around the observatory (purely atmospheric).
    ambient_emit_t_ -= real_dt;
    if (ambient_emit_t_ <= 0.0f) {
        ambient_emit_t_ = (phase_ == Phase::Victory)
                              ? 0.07f
                              : (engine_.rhi().capabilities().is_software_adapter() ? 0.40f : 0.15f);
        const float ang = rand01() * 6.2831853f;
        const float rad = 7.0f + rand01() * 11.0f;
        const bool cyan = rand01() < 0.55f;
        engine_.renderer().particles().emit_burst({std::cos(ang) * rad, 2.2f + rand01() * 5.5f, std::sin(ang) * rad - 2.0f},
                                                  1u, cyan ? Vec3{0.28f, 0.85f, 1.35f} : Vec3{1.35f, 0.90f, 0.34f},
                                                  0.15f, 0.65f, 0.055f, 1.5f);
    }

    update_float_texts(real_dt);
    update_fx(real_dt);
    update_tiles(real_dt, overall_clock_);
    update_player_visuals(real_dt);
    update_enemy_visuals(real_dt);
    update_rift_visuals(real_dt);
    update_trail_visuals(real_dt);
    update_decor(real_dt, overall_clock_);
    update_camera(real_dt, host_input);
    update_scene_fx(real_dt, host_input);
    submit_lights(real_dt);
    draw_hud(host_input);

    (void)engine_.tick(static_cast<double>(last_dt_));

    // Telemetry snapshot.
    summary_.phase = phase_;
    summary_.round = round_;
    summary_.score = score_;
    summary_.tiles_claimed = total_tiles_claimed_;
    summary_.loops_closed = loops_closed_;
    summary_.enemies_slain = enemies_slain_;
    summary_.max_combo = static_cast<uint32_t>(std::max(max_combo_, 1));
    summary_.hits_taken = hits_taken_;
    summary_.elapsed_sec = run_time_;
    summary_.purified_ratio = tiles_total_ > 0 ? static_cast<float>(tiles_purified_) / static_cast<float>(tiles_total_) : 0.0f;
    summary_.victory = victory_;
    summary_.rank = rank_;
    summary_.fps = static_cast<double>(fps_smooth_);
    summary_.draw_calls = static_cast<uint32_t>(engine_.renderer().last_stats().visible_instances);
    summary_.peak_particles = std::max(summary_.peak_particles, engine_.renderer().particles().active_estimate());
    summary_.peak_entities = std::max(summary_.peak_entities,
                                      static_cast<uint32_t>(engine_.renderer().last_stats().visible_instances +
                                                            engine_.renderer().last_stats().culled_instances));
    engine_.clear_point_lights();
}

void LunarLoomGame::run_headless_selftest(int frames) noexcept {
    headless_selftest_ = true;
    auto_pilot_ = true;
    autopilot_invincible_ = true;
    start_run();
    platform::InputSnapshot dummy{};
    for (int f = 0; f < frames; ++f) {
        if (phase_ == Phase::Victory || phase_ == Phase::GameOver) break;
        update_and_render(1.0f / 30.0f, dummy);
    }
    std::printf(
        "[LunarLoom] SELFTEST phase=%u round=%d victory=%d score=%u tiles=%u loops=%u enemies=%u maxCombo=%u hits=%u time=%.1fs rank=%c\n",
        static_cast<unsigned>(phase_), round_ + 1, victory_ ? 1 : 0, score_, total_tiles_claimed_,
        loops_closed_, enemies_slain_, static_cast<unsigned>(std::max(max_combo_, 1)), hits_taken_,
        static_cast<double>(run_time_), rank_);
    headless_selftest_ = false;
    auto_pilot_ = false;
    autopilot_invincible_ = false;
}

} // namespace moonlite::lunar_loom
