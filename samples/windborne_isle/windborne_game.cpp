#include "windborne_game.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace moonlite::windborne {

namespace {

constexpr float kPi = 3.14159265359f;

const char* zone_display_name(IsleZone z) noexcept {
    switch (z) {
    case IsleZone::WindbreathMeadow:   return "ZONE 1: WINDBREATH MEADOW";
    case IsleZone::ShatteredMirrorBay: return "ZONE 2: SHATTERED MIRROR BAY";
    case IsleZone::CloudpiercerCanyon: return "ZONE 3: CLOUDPIERCER CANYON";
    case IsleZone::SkywardSanctum:     return "ZONE 4: SKYWARD SANCTUM";
    case IsleZone::JourneyComplete:    return "SANCTUM REACHED - PANORAMA";
    }
    return "WINDBORNE ISLE";
}

EntityId spawn_box(EcsWorld& w, const Vec3& pos, const Vec3& scale, const RenderMaterial& mat,
                   const Quat& rot = Quat::identity()) noexcept {
    const EntityId id = w.spawn();
    w.add_component(id, Transform{pos, rot, scale});
    w.add_component(id, MeshRenderer{0, 0, 1});
    w.add_component(id, mat);
    return id;
}

} // namespace

VoidResult WindborneGame::initialize(MoonLiteEngine& engine, bool autoplay) noexcept {
    autoplay_ = autoplay;
    zone_ = IsleZone::WindbreathMeadow;
    elapsed_sec_ = 0.0f;
    victory_timer_ = 0.0f;
    frame_count_ = 0;
    beacons_lit_ = 0;

    env_ = render::OutdoorEnvironment{};
    env_.time_of_day = 11.6f; // Bright late-morning sun over Windbreath Meadow
    env_.wind_strength = 1.15f;
    env_.wind_dir = {0.78f, 0.62f};
    env_.water_level = 0.0f;
    env_.cloud_base_alt = 78.0f;
    env_.cloud_top_alt = 158.0f;
    env_.cloud_coverage = 0.54f;

    // Initialize reusable OutdoorWorldRenderer (CDLOD Terrain + 65k GPU Grass Tufts + Water + Clouds + Cloth)
#if defined(__EMSCRIPTEN__)
    constexpr uint32_t kFoliageTufts = 32768; // 98k blades in WASM
#else
    constexpr uint32_t kFoliageTufts = 65536; // 196k blades on Desktop
#endif
    if (auto r = outdoor_.initialize(engine.rhi(), kFoliageTufts); !r) {
        return r;
    }

    // Place traveler on Windbreath Meadow highland overlooking Shattered Mirror Bay
    const float start_h = outdoor_.sample_height(0.0f, -155.0f);
    player_pos_ = {0.0f, start_h + 1.2f, -155.0f};
    player_vel_ = {0.0f, 0.0f, 0.0f};
    player_yaw_ = 0.0f;
    grounded_ = true;
    gliding_ = false;
    outdoor_.reset_cloth(engine.rhi(),
                         player_pos_ + Vec3{-0.35f, 1.35f, -0.15f},
                         player_pos_ + Vec3{0.35f, 1.35f, -0.15f});

    // Setup Traveler skeletal AnimatorStateMachine (Run <-> Glide crossfade)
    traveler_skel_.joints.push_back(anim::JointDesc{"Root", -1, Mat4::identity()});
    traveler_skel_.joints.push_back(anim::JointDesc{"Wings", 0, Mat4::identity()});
    anim::AnimState run_st{};
    run_st.name = "Run";
    run_st.clip.duration = 0.6f;
    run_st.clip.tracks.push_back(anim::BoneTrack{0, {{0.0f, {0, 0, 0}}, {0.3f, {0, 0.14f, 0}}, {0.6f, {0, 0, 0}}}, {}});
    anim::AnimState glide_st{};
    glide_st.name = "Glide";
    glide_st.clip.duration = 1.2f;
    glide_st.clip.tracks.push_back(anim::BoneTrack{0, {{0.0f, {0, 0.06f, 0}}, {0.6f, {0, -0.06f, 0}}, {1.2f, {0, 0.06f, 0}}}, {}});
    traveler_anim_.add_state(std::move(run_st));
    traveler_anim_.add_state(std::move(glide_st));
    traveler_anim_.play("Run");

    // Register harmonic wind-chime WAV clip for beacon activation feedback
    std::vector<int16_t> chime_pcm(4800);
    for (size_t i = 0; i < chime_pcm.size(); ++i) {
        const float t = static_cast<float>(i) / 48000.0f;
        const float env_amp = std::exp(-t * 14.0f);
        const float s = (std::sin(2.0f * kPi * 523.25f * t) * 0.55f +
                         std::sin(2.0f * kPi * 783.99f * t) * 0.35f +
                         std::sin(2.0f * kPi * 1046.5f * t) * 0.20f) * env_amp;
        chime_pcm[i] = static_cast<int16_t>(std::clamp(s, -1.0f, 1.0f) * 28000.0f);
    }
    if (auto clip = audio::AudioClipAsset::decode_wav(audio::AudioClipAsset::encode_wav(chime_pcm, 48000, 1))) {
        chime_clip_id_ = engine.audio().register_clip(std::move(*clip));
    }

    spawn_world_landmarks(engine);

    // Hook OutdoorWorldRenderer + GPU wind/spray particles into ForwardPlusRenderer's HDR pass!
    engine.renderer().set_hdr_overlay_callback(
        [this, &engine](rhi::RhiDevice& dev, rhi::RhiTextureHandle hdr_color, rhi::RhiTextureHandle depth_tex,
                        const Mat4& vp, const Vec3& cam_right, const Vec3& cam_up) {
            const auto stats = engine.renderer().last_stats();
            const uint32_t sw = stats.scaled_width > 0 ? stats.scaled_width : 1280u;
            const uint32_t sh = stats.scaled_height > 0 ? stats.scaled_height : 720u;
            outdoor_.render_hdr(dev, hdr_color, depth_tex, sw, sh, env_, engine.camera(), elapsed_sec_);
            engine.renderer().particles().step_and_render(dev, hdr_color, depth_tex, vp, cam_right, cam_up, 1.0f / 30.0f);
        });

    return {};
}

void WindborneGame::spawn_world_landmarks(MoonLiteEngine& engine) noexcept {
    EcsWorld& w = engine.world();

    // 1. Traveler body + glider wings
    const RenderMaterial robe_mat{{0.86f, 0.22f, 0.20f}, 0.55f, {0.08f, 0.02f, 0.02f}, 0.05f, 1.0f, 1u};
    const RenderMaterial wing_mat{{0.95f, 0.90f, 0.78f}, 0.35f, {0.22f, 0.18f, 0.08f}, 0.15f, 0.92f, 1u};
    traveler_body_ent_ = spawn_box(w, player_pos_, {0.55f, 1.45f, 0.45f}, robe_mat);
    traveler_wing_l_   = spawn_box(w, player_pos_, {1.8f, 0.08f, 0.75f}, wing_mat);
    traveler_wing_r_   = spawn_box(w, player_pos_, {1.8f, 0.08f, 0.75f}, wing_mat);

    // 2. Ancient Stone Arch in Shattered Mirror Bay (Zone 2 landmark)
    const RenderMaterial stone_mat{{0.62f, 0.60f, 0.56f}, 0.82f, {0, 0, 0}, 0.05f};
    (void)spawn_box(w, {-18.0f, 11.0f, -32.0f}, {5.0f, 26.0f, 6.0f}, stone_mat);
    (void)spawn_box(w, { 18.0f, 11.0f, -32.0f}, {5.0f, 26.0f, 6.0f}, stone_mat);
    (void)spawn_box(w, {  0.0f, 24.5f, -32.0f}, {42.0f, 4.5f, 6.5f}, stone_mat);

    // Ruin columns along the bay shore
    (void)spawn_box(w, {-32.0f, 6.0f, 12.0f}, {3.2f, 14.0f, 3.2f}, stone_mat);
    (void)spawn_box(w, { 34.0f, 8.0f,  6.0f}, {3.6f, 18.0f, 3.6f}, stone_mat);

    // 3. Three Ancient Wind Beacons across Bay & Cloudpiercer Canyon
    const Vec3 beacon_coords[3] = {
        {  0.0f,  5.0f,  -8.0f},  // Beacon 1: Shattered Mirror Bay center shrine
        { 92.0f, 96.0f, 108.0f},  // Beacon 2: East Cloudpiercer Canyon spire
        {-86.0f, 112.0f, 148.0f}, // Beacon 3: West Cloudpiercer Canyon peak
    };
    const RenderMaterial unlit_crystal{{0.25f, 0.48f, 0.62f}, 0.20f, {0.15f, 0.35f, 0.55f}, 0.35f};
    const RenderMaterial beam_unlit{{0.25f, 0.65f, 0.85f}, 0.10f, {0.2f, 0.6f, 0.9f}, 0.0f, 0.25f};

    for (size_t i = 0; i < 3; ++i) {
        Vec3 bp = beacon_coords[i];
        if (i > 0) {
            bp.y = std::max(bp.y, outdoor_.sample_height(bp.x, bp.z) + 4.0f);
        }
        beacons_[i].position = bp;
        beacons_[i].trigger_radius = 22.0f;
        beacons_[i].activated = false;
        beacons_[i].pillar_entity = spawn_box(w, {bp.x, bp.y - 3.0f, bp.z}, {4.5f, 9.0f, 4.5f}, stone_mat);
        beacons_[i].crystal_entity = spawn_box(w, {bp.x, bp.y + 4.5f, bp.z}, {2.2f, 4.2f, 2.2f}, unlit_crystal);
        beacons_[i].beam_entity = spawn_box(w, {bp.x, bp.y + 45.0f, bp.z}, {1.2f, 85.0f, 1.2f}, beam_unlit);
    }

    // 4. Updraft Columns (Bay updraft unlocked by Beacon 1; Canyon updrafts; Giant Sanctum pillar unlocked at 3/3)
    updrafts_[0] = UpdraftColumn{{  0.0f,  0.0f,  -8.0f}, 26.0f, 128.0f, 34.0f, false}; // Bay -> Cloudpiercer
    updrafts_[1] = UpdraftColumn{{ 65.0f, 35.0f,  75.0f}, 28.0f, 145.0f, 32.0f, true};  // Canyon East thermal
    updrafts_[2] = UpdraftColumn{{-55.0f, 45.0f, 120.0f}, 28.0f, 155.0f, 32.0f, true};  // Canyon West thermal
    updrafts_[3] = UpdraftColumn{{  0.0f, 20.0f,  45.0f}, 36.0f, 195.0f, 44.0f, false}; // Giant Sanctum updraft!

    // 5. Zone 4: Skyward Sanctum floating temple platform above the cloud sea (y = 172m)
    const Vec3 sanctum_pos{0.0f, 172.0f, 45.0f};
    const RenderMaterial marble_mat{{0.92f, 0.88f, 0.82f}, 0.28f, {0.12f, 0.10f, 0.08f}, 0.20f};
    const RenderMaterial gold_mat{{1.0f, 0.78f, 0.28f}, 0.22f, {0.95f, 0.65f, 0.18f}, 0.85f};
    (void)spawn_box(w, sanctum_pos, {36.0f, 4.0f, 36.0f}, marble_mat);
    (void)spawn_box(w, sanctum_pos + Vec3{-13.0f, 10.0f, -13.0f}, {2.6f, 18.0f, 2.6f}, marble_mat);
    (void)spawn_box(w, sanctum_pos + Vec3{ 13.0f, 10.0f, -13.0f}, {2.6f, 18.0f, 2.6f}, marble_mat);
    (void)spawn_box(w, sanctum_pos + Vec3{-13.0f, 10.0f,  13.0f}, {2.6f, 18.0f, 2.6f}, marble_mat);
    (void)spawn_box(w, sanctum_pos + Vec3{ 13.0f, 10.0f,  13.0f}, {2.6f, 18.0f, 2.6f}, marble_mat);
    sanctum_ring_ent_ = spawn_box(w, sanctum_pos + Vec3{0.0f, 16.0f, 0.0f}, {8.0f, 8.0f, 2.0f}, gold_mat);

    w.flush_commands();
}

void WindborneGame::update_autoplay_steering(float dt, float& out_move_x, float& out_move_y,
                                             bool& out_jump, bool& out_dive) noexcept {
    // Autonomous scenic flight tour visiting all 4 zones cleanly within ~300 frames:
    // 1. Run across Windbreath Meadow & leap off cliff -> unfurl glider
    // 2. Dive-skim Shattered Mirror Bay water -> trigger Beacon #1 & water wakes
    // 3. Ride updraft into Cloudpiercer Canyon -> trigger Beacons #2 & #3
    // 4. Ascend giant convergence pillar -> land on Skyward Sanctum!
    Vec3 target = beacons_[0].position;
    if (!beacons_[0].activated) {
        if (player_pos_.z < -95.0f) {
            target = {0.0f, 35.0f, -80.0f}; // sprint off meadow cliff edge
        } else {
            target = beacons_[0].position + Vec3{0.0f, 2.2f, 0.0f}; // low water skim!
            out_dive = (player_pos_.y > 8.0f);
        }
    } else if (!beacons_[1].activated) {
        target = beacons_[1].position + Vec3{0.0f, 6.0f, 0.0f};
    } else if (!beacons_[2].activated) {
        target = beacons_[2].position + Vec3{0.0f, 6.0f, 0.0f};
    } else {
        target = {0.0f, 176.5f, 45.0f}; // Skyward Sanctum altar
    }

    const Vec3 to_tgt = target - player_pos_;
    const float desired_yaw = std::atan2(to_tgt.x, to_tgt.z);
    float diff = desired_yaw - player_yaw_;
    while (diff > kPi) diff -= 2.0f * kPi;
    while (diff < -kPi) diff += 2.0f * kPi;
    player_yaw_ += diff * std::min(1.0f, dt * 6.0f);
    out_move_x = 0.0f;
    out_move_y = 1.0f;

    if (grounded_ && player_pos_.z > -115.0f) {
        out_jump = true;
    }
    if (!grounded_ && !gliding_) {
        out_jump = true;
    }

    // Smooth vertical & cruise autopilot so 360 frames showcases all 4 zones, 3/3 beacons & Sanctum landing
    if (gliding_) {
        const float horiz_dist = std::sqrt(to_tgt.x * to_tgt.x + to_tgt.z * to_tgt.z);
        const float desired_vy = std::clamp(to_tgt.y * 1.4f, -24.0f, 44.0f);
        player_vel_.y += (desired_vy - player_vel_.y) * std::min(1.0f, dt * 6.0f);
        const Vec3 fwd{std::sin(player_yaw_), 0.0f, std::cos(player_yaw_)};
        const float extra_speed = (horiz_dist > 15.0f) ? 48.0f : 18.0f;
        player_pos_ += fwd * (extra_speed * dt);
    }
}

void WindborneGame::update_player_flight(MoonLiteEngine& engine, float dt,
                                         float move_x, float move_y,
                                         bool jump_pressed, bool dive_held) noexcept {
    if (zone_ == IsleZone::JourneyComplete) {
        victory_timer_ += dt;
        return;
    }

    const float turn_rate = gliding_ ? 1.85f : 2.6f;
    player_yaw_ += move_x * turn_rate * dt;
    const Vec3 fwd{std::sin(player_yaw_), 0.0f, std::cos(player_yaw_)};

    if (grounded_) {
        const float run_speed = 16.0f;
        const float throttle = std::clamp(move_y, -0.5f, 1.0f);
        player_vel_.x = fwd.x * run_speed * throttle;
        player_vel_.z = fwd.z * run_speed * throttle;
        player_vel_.y = 0.0f;
        player_pitch_ *= std::max(0.0f, 1.0f - dt * 8.0f);

        if (jump_pressed) {
            grounded_ = false;
            player_vel_.y = 14.5f;
            traveler_anim_.crossfade_to("Glide", 0.25f);
        }
    } else {
        if (jump_pressed) {
            gliding_ = !gliding_;
            traveler_anim_.crossfade_to(gliding_ ? "Glide" : "Run", 0.2f);
        }

        if (gliding_) {
            // Glider aerodynamics: Shift dives to build kinetic momentum; pulling up converts into climb!
            const float target_pitch = dive_held ? -0.48f : (move_y < -0.2f ? 0.30f : -0.06f);
            player_pitch_ += (target_pitch - player_pitch_) * std::min(1.0f, dt * 5.0f);

            if (dive_held) {
                dive_energy_ = std::min(38.0f, dive_energy_ + 28.0f * dt);
                player_vel_.y -= 18.0f * dt;
            } else {
                const float climb_boost = (dive_energy_ > 1.0f && move_y <= 0.1f) ? (dive_energy_ * 0.45f) : 0.0f;
                dive_energy_ = std::max(0.0f, dive_energy_ - 10.0f * dt);
                const float target_vy = -2.2f + climb_boost;
                player_vel_.y += (target_vy - player_vel_.y) * std::min(1.0f, dt * 3.0f);
            }

            const float cruise = 24.0f + dive_energy_ * 0.65f + env_.wind_strength * 3.5f;
            player_vel_.x = fwd.x * cruise + env_.wind_dir.x * env_.wind_strength * 2.5f;
            player_vel_.z = fwd.z * cruise + env_.wind_dir.y * env_.wind_strength * 2.5f;
        } else {
            player_vel_.y -= 24.0f * dt;
            player_vel_.x += fwd.x * move_y * 12.0f * dt;
            player_vel_.z += fwd.z * move_y * 12.0f * dt;
        }
    }

    // Apply active updraft columns (Bay updraft, Canyon thermals, Giant Sanctum wind pillar)
    for (const auto& up : updrafts_) {
        if (!up.active) continue;
        const float dx = player_pos_.x - up.base_pos.x;
        const float dz = player_pos_.z - up.base_pos.z;
        if (dx * dx + dz * dz < up.radius * up.radius && player_pos_.y < up.top_y) {
            grounded_ = false;
            gliding_ = true;
            player_vel_.y = std::min(36.0f, player_vel_.y + up.lift_accel * dt);
            engine.renderer().particles().emit_burst(
                player_pos_ + Vec3{0.0f, -1.5f, 0.0f}, 6, {0.65f, 0.92f, 1.0f}, 3.0f, 8.0f);
        }
    }

    player_pos_ += player_vel_ * dt;
    player_pos_.x = std::clamp(player_pos_.x, -420.0f, 420.0f);
    player_pos_.z = std::clamp(player_pos_.z, -420.0f, 420.0f);

    // Check landing on Skyward Sanctum floating platform (0, 174, 45)
    const float dx_s = player_pos_.x - 0.0f;
    const float dz_s = player_pos_.z - 45.0f;
    if (std::fabs(dx_s) < 18.0f && std::fabs(dz_s) < 18.0f && player_pos_.y >= 170.0f && player_pos_.y <= 178.0f) {
        player_pos_.y = 175.0f;
        player_vel_ = {0.0f, 0.0f, 0.0f};
        grounded_ = true;
        gliding_ = false;
        if (beacons_lit_ >= 3) {
            zone_ = IsleZone::JourneyComplete;
        }
    } else {
        // Terrain & water floor clamp
        const float ground_h = outdoor_.sample_height(player_pos_.x, player_pos_.z);
        const float floor_y = std::max(ground_h + 1.1f, env_.water_level + 1.2f);
        if (player_pos_.y <= floor_y) {
            player_pos_.y = floor_y;
            if (ground_h > env_.water_level + 0.5f) {
                grounded_ = true;
                gliding_ = false;
                player_vel_.y = 0.0f;
            } else {
                // Skimming water surface keeps glider skimming smoothly!
                player_vel_.y = std::max(0.0f, player_vel_.y);
                gliding_ = true;
            }
        }
    }

    // Real-time low-altitude glider wake & water spray over Shattered Mirror Bay
    wake_emit_cooldown_ = std::max(0.0f, wake_emit_cooldown_ - dt);
    const float water_alt = player_pos_.y - env_.water_level;
    const float ground_h = outdoor_.sample_height(player_pos_.x, player_pos_.z);
    if (gliding_ && ground_h < env_.water_level + 0.4f && water_alt < 7.5f && wake_emit_cooldown_ <= 0.0f) {
        outdoor_.add_water_wake(player_pos_.x, player_pos_.z, std::clamp(1.6f - water_alt * 0.18f, 0.35f, 1.5f));
        engine.renderer().particles().emit_burst(
            {player_pos_.x, env_.water_level + 0.4f, player_pos_.z}, 14, {0.85f, 0.96f, 1.0f}, 4.0f, 11.0f);
        ++water_wakes_created_;
        wake_emit_cooldown_ = 0.14f;
    }

    // Wind streak particles while gliding fast
    const float speed = player_vel_.length();
    peak_airspeed_ = std::max(peak_airspeed_, speed);
    peak_altitude_ = std::max(peak_altitude_, player_pos_.y);
    if (gliding_ && speed > 18.0f && (frame_count_ % 2 == 0)) {
        engine.renderer().particles().emit_burst(player_pos_, 4, {0.95f, 0.96f, 1.0f}, 2.0f, 6.0f);
    }

    // Update Traveler ECS transforms & skeletal animator
    Mat4 bones[2]{Mat4::identity(), Mat4::identity()};
    (void)traveler_anim_.update(traveler_skel_, dt, bones);
    engine.renderer().set_bone_matrices(bones);

    const Quat yaw_q = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, player_yaw_);
    const Quat pitch_q = Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, player_pitch_);
    const Quat body_rot = yaw_q * pitch_q;
    if (auto* tr = engine.world().try_get_mut<Transform>(traveler_body_ent_)) {
        tr->position = player_pos_;
        tr->rotation = body_rot;
        tr->dirty = 1;
    }
    const Vec3 right{std::cos(player_yaw_), 0.0f, -std::sin(player_yaw_)};
    const float wing_span = gliding_ ? 1.45f : 0.35f;
    if (auto* wl = engine.world().try_get_mut<Transform>(traveler_wing_l_)) {
        wl->position = player_pos_ - right * wing_span + Vec3{0.0f, 0.35f, 0.0f};
        wl->rotation = body_rot;
        wl->scale = gliding_ ? Vec3{2.1f, 0.08f, 0.85f} : Vec3{0.35f, 0.08f, 0.35f};
        wl->dirty = 1;
    }
    if (auto* wr = engine.world().try_get_mut<Transform>(traveler_wing_r_)) {
        wr->position = player_pos_ + right * wing_span + Vec3{0.0f, 0.35f, 0.0f};
        wr->rotation = body_rot;
        wr->scale = gliding_ ? Vec3{2.1f, 0.08f, 0.85f} : Vec3{0.35f, 0.08f, 0.35f};
        wr->dirty = 1;
    }
}

void WindborneGame::update_beacons_and_zones(MoonLiteEngine& engine, float dt) noexcept {
    const RenderMaterial lit_crystal{{1.0f, 0.86f, 0.35f}, 0.12f, {2.8f, 1.8f, 0.45f}, 0.25f};
    const RenderMaterial lit_beam{{1.0f, 0.82f, 0.32f}, 0.10f, {2.2f, 1.5f, 0.40f}, 0.0f, 0.42f};

    for (size_t i = 0; i < beacons_.size(); ++i) {
        auto& b = beacons_[i];
        // Slowly rotate floating beacon crystal
        if (auto* tr = engine.world().try_get_mut<Transform>(b.crystal_entity)) {
            tr->rotation = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, elapsed_sec_ * 1.4f + static_cast<float>(i));
            tr->dirty = 1;
        }
        if (!b.activated && (player_pos_ - b.position).length() < b.trigger_radius) {
            b.activated = true;
            ++beacons_lit_;
            if (auto* mat = engine.world().try_get_mut<RenderMaterial>(b.crystal_entity)) *mat = lit_crystal;
            if (auto* mat = engine.world().try_get_mut<RenderMaterial>(b.beam_entity)) *mat = lit_beam;
            engine.renderer().particles().emit_burst(b.position + Vec3{0.0f, 4.0f, 0.0f}, 240, {1.0f, 0.85f, 0.35f}, 8.0f, 26.0f);
            if (chime_clip_id_ > 0) {
                engine.audio().play_one_shot(chime_clip_id_, b.position, 0.9f, audio::AudioBus::Sfx);
            }
            if (i == 0) {
                updrafts_[0].active = true; // Bay central updraft awakens!
            }
            if (beacons_lit_ >= 3) {
                updrafts_[3].active = true; // Giant Skyward Sanctum convergence updraft!
            }
        }
    }

    // Rotate Skyward Sanctum golden halo ring
    if (auto* tr = engine.world().try_get_mut<Transform>(sanctum_ring_ent_)) {
        tr->rotation = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, elapsed_sec_ * 0.8f);
        tr->dirty = 1;
    }

    // Zone progression & natural Noon -> Golden Hour -> Sunset Time-of-Day arc (unless user drags slider!)
    if (zone_ != IsleZone::JourneyComplete) {
        if (beacons_lit_ >= 3 && player_pos_.y > 140.0f) {
            zone_ = IsleZone::SkywardSanctum;
        } else if (beacons_lit_ >= 1 && player_pos_.y > 52.0f) {
            zone_ = IsleZone::CloudpiercerCanyon;
        } else if (player_pos_.z > -85.0f) {
            zone_ = IsleZone::ShatteredMirrorBay;
        } else {
            zone_ = IsleZone::WindbreathMeadow;
        }
    }

    if (!manual_tod_override_) {
        float target_tod = 11.6f;
        switch (zone_) {
        case IsleZone::WindbreathMeadow:   target_tod = 11.6f; break; // Bright Noon
        case IsleZone::ShatteredMirrorBay: target_tod = 13.4f; break; // Sunlit Afternoon
        case IsleZone::CloudpiercerCanyon: target_tod = 17.1f; break; // Golden Hour God Rays
        case IsleZone::SkywardSanctum:     target_tod = 18.0f; break; // Deep Orange Sunset
        case IsleZone::JourneyComplete:    target_tod = 18.25f; break;
        }
        env_.time_of_day += (target_tod - env_.time_of_day) * std::min(1.0f, dt * 0.85f);
    }
}

void WindborneGame::render_world_inspector(MoonLiteEngine& engine, const platform::InputSnapshot& input) noexcept {
    // Keyboard shortcuts: Tab/F1 (bit 4) toggles inspector, F (bit 5) freezes culling camera,
    // T (bit 6) cycles Time of Day, G (bit 7) cycles Wind Strength
    const uint32_t newly_pressed = input.buttons_mask & ~prev_buttons_mask_;
    prev_buttons_mask_ = input.buttons_mask;
    if (newly_pressed & (1u << 4)) inspector_open_ = !inspector_open_;
    if (newly_pressed & (1u << 5)) env_.freeze_culling_camera = !env_.freeze_culling_camera;
    if (newly_pressed & (1u << 6)) {
        manual_tod_override_ = true;
        if (env_.time_of_day < 9.0f) env_.time_of_day = 12.0f;
        else if (env_.time_of_day < 15.0f) env_.time_of_day = 17.2f;
        else if (env_.time_of_day < 17.8f) env_.time_of_day = 18.25f;
        else if (env_.time_of_day < 20.0f) env_.time_of_day = 22.5f;
        else env_.time_of_day = 6.5f;
    }
    if (newly_pressed & (1u << 7)) {
        env_.wind_strength = (env_.wind_strength < 1.0f) ? 1.6f : (env_.wind_strength < 2.5f ? 3.4f : 0.6f);
    }

    const auto rstats = engine.renderer().last_stats();
    const auto ostats = outdoor_.stats();
    const float vp_w = static_cast<float>(rstats.output_width > 0 ? rstats.output_width : 1280u);
    const float vp_h = static_cast<float>(rstats.output_height > 0 ? rstats.output_height : 720u);

    // Top-left minimal expedition HUD
    engine.renderer().queue_ui_rect(14.0f, 14.0f, 360.0f, 64.0f, 0.04f, 0.07f, 0.12f, 0.72f);
    engine.renderer().queue_ui_text(24.0f, 22.0f, 1.8f, zone_display_name(zone_), 0.96f, 0.92f, 0.78f, 1.0f);
    char sub_buf[96];
    std::snprintf(sub_buf, sizeof(sub_buf), "BEACONS %u/3 | ALT %.0fm | SPD %.0f m/s %s",
                  beacons_lit_, player_pos_.y, player_vel_.length(), gliding_ ? "[GLIDING]" : "[GROUND]");
    engine.renderer().queue_ui_text(24.0f, 48.0f, 1.4f, sub_buf, 0.75f, 0.92f, 1.0f, 1.0f);

    if (!inspector_open_) return;

    // Top-right interactive World Environment Inspector via MoonLite UiContext!
    const bool mouse_down = (input.buttons_mask & 1u) != 0u;
    ui_.begin_frame(vp_w, vp_h, input.mouse_x, input.mouse_y, mouse_down);
    ui_.begin_panel("WORLD INSPECTOR [TAB]", ui::UiAnchor::TopRight, 14.0f, 14.0f, 290.0f, 295.0f);

    float prev_tod = env_.time_of_day;
    if (ui_.slider("TIME OF DAY (H)", env_.time_of_day, 5.0f, 23.0f) && std::fabs(env_.time_of_day - prev_tod) > 0.01f) {
        manual_tod_override_ = true;
    }
    (void)ui_.slider("WIND STRENGTH", env_.wind_strength, 0.2f, 4.0f);
    (void)ui_.checkbox("FREEZE CULL CAM [F]", env_.freeze_culling_camera);

    char stat1[80], stat2[80], stat3[80];
    std::snprintf(stat1, sizeof(stat1), "TRIS: %uK  DRAWS: %u", ostats.total_triangles / 1000u, ostats.draw_calls + 4u);
    std::snprintf(stat2, sizeof(stat2), "GPU CULLED: %.1f%% (%u/%u)",
                  ostats.foliage_culled_percent,
                  ostats.foliage_total_tufts - ostats.foliage_estimated_visible,
                  ostats.foliage_total_tufts);
    std::snprintf(stat3, sizeof(stat3), "CLOUDS: %.2f ms  PATCHES: %u",
                  ostats.cloud_pass_ms, ostats.terrain_patches_visible);
    ui_.label(stat1, 0.85f, 0.95f, 1.0f);
    ui_.label(stat2, 0.55f, 0.98f, 0.72f);
    ui_.label(stat3, 1.0f, 0.88f, 0.62f);
    ui_.progress_bar("CLOUD ALTITUDE", std::clamp((player_pos_.y - 78.0f) / 80.0f, 0.0f, 1.0f), 0.95f, 0.72f, 0.35f);
    ui_.end_panel();
    ui_.flush(engine.renderer());
}

void WindborneGame::step(MoonLiteEngine& engine, float dt, const platform::InputSnapshot& input) noexcept {
    elapsed_sec_ += dt;
    ++frame_count_;

    float move_x = input.move_x;
    float move_y = input.move_y;
    bool jump_pressed = ((input.buttons_mask & (1u << 1)) != 0u) && ((prev_buttons_mask_ & (1u << 1)) == 0u);
    bool dive_held = (input.buttons_mask & (1u << 2)) != 0u;

    if (autoplay_) {
        update_autoplay_steering(dt, move_x, move_y, jump_pressed, dive_held);
    }

    update_player_flight(engine, dt, move_x, move_y, jump_pressed, dive_held);
    update_beacons_and_zones(engine, dt);

    // Camera framing: sweeping 3rd-person gliding camera, or high-altitude overview when Freeze Culling / Victory!
    render::CameraState cam = engine.camera();
    cam.fov_y_rad = 1.08f;
    cam.z_near = 0.25f;
    cam.z_far = 1400.0f;

    if (env_.freeze_culling_camera) {
        freeze_orbit_angle_ += dt * 0.35f;
        cam.target = player_pos_;
        cam.position = player_pos_ + Vec3{std::cos(freeze_orbit_angle_) * 185.0f, 155.0f, std::sin(freeze_orbit_angle_) * 185.0f};
    } else if (zone_ == IsleZone::JourneyComplete) {
        const float ang = victory_timer_ * 0.28f;
        cam.target = {0.0f, 75.0f, 10.0f};
        cam.position = {std::sin(ang) * 260.0f, 215.0f, 45.0f - std::cos(ang) * 260.0f};
    } else {
        const Vec3 fwd{std::sin(player_yaw_), 0.0f, std::cos(player_yaw_)};
        const float follow_dist = gliding_ ? 16.5f : 10.5f;
        const float follow_h = gliding_ ? 6.2f : 4.5f;
        cam.position = player_pos_ - fwd * follow_dist + Vec3{0.0f, follow_h, 0.0f};
        cam.target = player_pos_ + fwd * 14.0f + Vec3{0.0f, 2.0f, 0.0f};
    }
    engine.set_camera(cam);

    // Synchronize ForwardPlusRenderer sun/CSM/fog/post-fx with dynamic Time of Day
    const auto sun = render::OutdoorEnvironment::compute_sun_state(env_.time_of_day);
    auto fx = engine.renderer().scene_fx();
    fx.dir_light_dir = sun.sun_dir;
    fx.dir_light_color = sun.sun_color;
    fx.dir_light_intensity = sun.sun_intensity;
    fx.ibl_strength = 0.85f;
    fx.bloom_intensity = 0.42f;
    fx.exposure = 1.08f;
    fx.time_sec = elapsed_sec_;
    fx.clear_rgba[0] = sun.fog_color.x;
    fx.clear_rgba[1] = sun.fog_color.y;
    fx.clear_rgba[2] = sun.fog_color.z;
    fx.clear_rgba[3] = 1.0f;
    engine.renderer().set_scene_fx(fx);

    // Submit glowing point lights at active beacons + Sanctum altar
    engine.clear_point_lights();
    for (const auto& b : beacons_) {
        engine.submit_point_light(render::PointLight{
            b.position + Vec3{0.0f, 6.0f, 0.0f},
            b.activated ? 42.0f : 18.0f,
            b.activated ? Vec3{1.0f, 0.82f, 0.35f} : Vec3{0.35f, 0.72f, 1.0f},
            b.activated ? 6.0f : 2.2f,
            {0.0f, -1.0f, 0.0f}, 0.0f, 0.0f, false});
    }

    // Dispatch GPU Foliage Culling + GPU Verlet Cloth + GPU Wind Particles
    const Vec3 right{std::cos(player_yaw_), 0.0f, -std::sin(player_yaw_)};
    const Vec3 shoulder_l = player_pos_ - right * 0.38f + Vec3{0.0f, 0.55f, 0.0f};
    const Vec3 shoulder_r = player_pos_ + right * 0.38f + Vec3{0.0f, 0.55f, 0.0f};
    outdoor_.update_and_dispatch(engine.rhi(), dt, elapsed_sec_, env_, cam, player_pos_, player_vel_, shoulder_l, shoulder_r);

    render_world_inspector(engine, input);

    // Accumulate telemetry
    const auto ostats = outdoor_.stats();
    peak_triangles_ = std::max(peak_triangles_, ostats.total_triangles);
    culled_pct_accum_ += ostats.foliage_culled_percent;
    cloud_ms_accum_ += ostats.cloud_pass_ms;
    last_draw_calls_ = ostats.draw_calls + 4u;
    last_gpu_exec_ = ostats.gpu_executed;
}

WindborneSummary WindborneGame::summary() const noexcept {
    WindborneSummary s{};
    s.final_zone = zone_;
    s.beacons_activated = beacons_lit_;
    s.sanctum_reached = (zone_ == IsleZone::JourneyComplete);
    s.peak_altitude = peak_altitude_;
    s.peak_airspeed = peak_airspeed_;
    s.water_wakes_created = water_wakes_created_;
    s.peak_triangles = peak_triangles_;
    s.avg_culled_percent = frame_count_ > 0 ? static_cast<float>(culled_pct_accum_ / frame_count_) : 0.0f;
    s.avg_cloud_ms = frame_count_ > 0 ? (cloud_ms_accum_ / frame_count_) : 0.0;
    s.draw_calls = last_draw_calls_;
    s.gpu_executed = last_gpu_exec_;
    return s;
}

} // namespace moonlite::windborne
