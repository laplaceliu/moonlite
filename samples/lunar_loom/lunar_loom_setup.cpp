#include "lunar_loom_game.hpp"

#include "lunar_loom_internal.hpp"
#include "assets/lunar_loom_font.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite::lunar_loom {

using namespace detail;

namespace {

constexpr float kPi = 3.14159265359f;

inline Quat yaw_quat(float radians) noexcept {
    return Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, radians);
}

} // namespace

// ======================= JS bridges =======================

void LunarLoomGame::js_sfx(const char* name, double value) noexcept {
    if (headless_selftest_) return;
#if defined(__EMSCRIPTEN__)
    EM_ASM({
        if (typeof window === 'undefined') return;
        if (window.LunarAudio && window.LunarAudio.sfx) {
            window.LunarAudio.sfx(UTF8ToString($0), $1);
        }
    }, name, value);
#else
    (void)name;
    (void)value;
#endif
}

void LunarLoomGame::js_set_music(int level) noexcept {
    if (js_music_level_ == static_cast<float>(level)) return;
    if (headless_selftest_) return;
    js_music_level_ = static_cast<float>(level);
#if defined(__EMSCRIPTEN__)
    EM_ASM({
        if (typeof window === 'undefined') return;
        if (window.LunarAudio && window.LunarAudio.setIntensity) {
            window.LunarAudio.setIntensity($0);
        }
    }, level);
#else
    (void)level;
#endif
}

void LunarLoomGame::js_hide_result() noexcept {
    if (headless_selftest_) return;
#if defined(__EMSCRIPTEN__)
    EM_ASM({
        if (typeof window === 'undefined') return;
        if (window.__lunarHideResult) window.__lunarHideResult();
    });
#endif
}

// ======================= Core setup =======================

VoidResult LunarLoomGame::initialize() noexcept {
    for (int gz = 0; gz < kGridDim; ++gz) {
        for (int gx = 0; gx < kGridDim; ++gx) {
            tile_index_[gz][gx] = -1;
        }
    }
    enemies_.assign(kMaxEnemies, Enemy{});

    load_font();
    if (auto r = sky_.initialize(engine_.rhi()); !r) {
        return r;
    }

    create_world_geometry();
    create_tiles();
    create_rifts();
    create_fx_pool();
    create_player_entities();
    install_render_callbacks();

    cam_.position = {0.0f, 10.8f, 22.5f};
    cam_.target = {-3.0f, 0.8f, -1.0f};
    cam_.fov_y_rad = 0.90f;
    cam_.aspect = 16.0f / 9.0f;
    cam_.z_near = 0.15f;
    cam_.z_far = 260.0f;
    cam_pos_smooth_ = cam_.position;
    cam_target_smooth_ = cam_.target;

    prepare_attract();
    return {};
}

void LunarLoomGame::load_font() noexcept {
    const std::span<const std::byte> font_bytes(
        reinterpret_cast<const std::byte*>(assets::kUiFontTtf), assets::kUiFontTtfSize);
    (void)engine_.renderer().load_ui_font_ttf(engine_.rhi(), font_bytes, 28.0f, 1024, 1024);
}

EntityId LunarLoomGame::spawn_box(const Vec3& pos, const Vec3& scale, const Vec3& color, float roughness,
                                  float metallic, const Vec3& emissive, const Quat& rot, uint32_t mesh_id,
                                  float alpha, uint32_t material_id) noexcept {
    auto& w = engine_.world();
    const EntityId e = w.spawn();
    w.add_component(e, Transform{pos, rot, scale, 1});
    w.add_component(e, MeshRenderer{mesh_id, material_id, 1});
    RenderMaterial rm{};
    rm.base_color = color;
    rm.roughness = roughness;
    rm.emissive = emissive;
    rm.metallic = metallic;
    rm.alpha = alpha;
    rm.bone_index = 0;
    w.add_component(e, rm);
    return e;
}

void LunarLoomGame::set_transform(EntityId id, const Vec3& pos, const Vec3& scale, const Quat& rot) noexcept {
    if (auto* t = engine_.world().try_get_mut<Transform>(id)) {
        t->position = pos;
        t->scale = scale;
        t->rotation = rot;
        t->dirty = 1;
    }
}

void LunarLoomGame::set_material(EntityId id, const Vec3& color, float roughness, float metallic,
                                 const Vec3& emissive, float alpha) noexcept {
    if (auto* m = engine_.world().try_get_mut<RenderMaterial>(id)) {
        m->base_color = color;
        m->roughness = roughness;
        m->metallic = metallic;
        m->emissive = emissive;
        m->alpha = alpha;
    }
}

void LunarLoomGame::set_visible(EntityId id, bool visible) noexcept {
    if (!id) return;
    if (auto* mr = engine_.world().try_get_mut<MeshRenderer>(id)) {
        if (visible) mr->flags |= 1u;
        else mr->flags &= ~1u;
    }
}

void LunarLoomGame::destroy_entity(EntityId id) noexcept {
    if (id) {
        (void)engine_.world().destroy(id);
    }
}

void LunarLoomGame::create_world_geometry() noexcept {
    const Vec3 dark_stone{0.024f, 0.030f, 0.060f};
    const Vec3 mid_stone{0.040f, 0.050f, 0.090f};

    // --- Layered obsidian observatory ---
    (void)spawn_box({0.0f, -0.78f, 0.0f}, {37.5f, 1.56f, 37.5f}, {0.008f, 0.012f, 0.028f}, 0.045f, 0.94f,
                    {0.001f, 0.002f, 0.006f});
    (void)spawn_box({0.0f, -1.60f, 0.0f}, {46.0f, 1.10f, 46.0f}, {0.014f, 0.020f, 0.042f}, 0.11f, 0.84f,
                    {0.001f, 0.003f, 0.008f});
    (void)spawn_box({0.0f, -2.35f, 0.0f}, {55.0f, 0.65f, 55.0f}, {0.010f, 0.016f, 0.034f}, 0.18f, 0.72f);

    // --- Dashed constellations circling the mirror field (pure cube segments) ---
    auto add_diamond_ring = [&](float radius, int count, int pattern_mod, int pattern_keep,
                                float seg_len, float seg_w, float seg_h, float y,
                                const Vec3& col, const Vec3& em, float rough, float metal) {
        for (int i = 0; i < count; ++i) {
            if (pattern_mod > 0 && (i % pattern_mod) >= pattern_keep) continue;
            const float a = (static_cast<float>(i) / static_cast<float>(count)) * 2.0f * kPi;
            const Vec3 pos{std::cos(a) * radius, y, std::sin(a) * radius};
            const EntityId e = spawn_box(pos, {seg_len, seg_h, seg_w}, col, rough, metal, em, yaw_quat(-(a + 1.5707963f)));
            floor_ring_ents_.push_back(e);
        }
    };
    // Outer rune ring (cyan) and inner gilded ring.
    add_diamond_ring(16.88f, 56, 7, 6, 1.22f, 0.15f, 0.05f, 0.030f, {0.12f, 0.20f, 0.34f}, {0.12f, 0.46f, 1.10f}, 0.16f, 0.4f);
    add_diamond_ring(16.18f, 40, 5, 4, 0.84f, 0.10f, 0.04f, 0.030f, {0.34f, 0.26f, 0.12f}, {0.82f, 0.52f, 0.18f}, 0.16f, 0.5f);
    add_diamond_ring(16.53f, 28, 4, 1, 0.26f, 0.07f, 0.03f, 0.028f, {0.20f, 0.30f, 0.48f}, {0.32f, 0.62f, 1.18f}, 0.15f, 0.35f);

    // --- Corner pillars ---
    auto add_pillar = [&](float x, float z, float height, bool with_crystal) {
        (void)spawn_box({x, 0.30f, z}, {2.9f, 0.60f, 2.9f}, mid_stone, 0.28f, 0.62f, {0.003f, 0.006f, 0.014f});
        const float body_h = height - 0.60f;
        (void)spawn_box({x, 0.60f + body_h * 0.5f, z}, {2.05f, body_h, 2.05f}, dark_stone, 0.24f, 0.66f,
                        {0.003f, 0.006f, 0.016f});
        (void)spawn_box({x, height + 0.16f, z}, {2.55f, 0.32f, 2.55f}, mid_stone, 0.22f, 0.72f);
        const float sx = (x > 0.0f) ? -1.0f : 1.0f;
        const float sz = (z > 0.0f) ? -1.0f : 1.0f;
        const float strip_h = body_h * 0.60f;
        const float strip_y = 0.60f + body_h * 0.52f;
        (void)spawn_box({x + sx * 1.05f, strip_y, z}, {0.085f, strip_h, 0.42f}, {0.08f, 0.14f, 0.26f}, 0.15f, 0.2f,
                        {0.14f, 0.82f, 1.52f});
        (void)spawn_box({x, strip_y, z + sz * 1.05f}, {0.42f, strip_h, 0.085f}, {0.08f, 0.14f, 0.26f}, 0.15f, 0.2f,
                        {0.14f, 0.82f, 1.52f});
        if (with_crystal) {
            const Quat cr = yaw_quat(0.785398f) * Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, 0.10f);
            const EntityId crystal = spawn_box({x, height + 1.28f, z}, {0.72f, 1.24f, 0.72f}, {0.72f, 0.58f, 0.32f},
                                               0.14f, 0.55f, {1.78f, 1.15f, 0.42f}, cr);
            (void)crystal;
            crystals_.push_back(PillarCrystal{crystal, {x, height + 1.28f, z},
                                               static_cast<float>(crystals_.size()) * 1.7f, 0.26f, 0.42f, cr});
        }
    };
    add_pillar(-16.6f, -16.6f, 7.0f, true);
    add_pillar( 16.6f, -16.6f, 7.0f, true);
    add_pillar(-16.6f,  16.6f, 3.3f, false);
    add_pillar( 16.6f,  16.6f, 3.3f, false);

    // --- Great gate towers flanking the eclipse ---
    for (int side = -1; side <= 1; side += 2) {
        const float x = 10.9f * static_cast<float>(side);
        const float z = -18.0f;
        const float h = 10.6f;
        (void)spawn_box({x, 0.35f, z}, {3.1f, 0.70f, 3.1f}, mid_stone, 0.26f, 0.62f);
        (void)spawn_box({x, 0.70f + (h - 0.70f) * 0.5f, z}, {2.0f, h - 0.70f, 2.0f}, dark_stone, 0.22f, 0.66f,
                        {0.003f, 0.006f, 0.016f});
        (void)spawn_box({x, h + 0.18f, z}, {2.55f, 0.36f, 2.55f}, mid_stone, 0.22f, 0.74f);
        (void)spawn_box({x, 5.6f, z + 1.05f}, {0.30f, 6.4f, 0.08f}, {0.09f, 0.16f, 0.30f}, 0.15f, 0.2f,
                        {0.16f, 0.92f, 1.68f});
        (void)spawn_box({x - 0.62f * static_cast<float>(side), 5.6f, z + 1.04f}, {0.07f, 4.6f, 0.07f}, {0.15f, 0.13f, 0.07f},
                        0.15f, 0.3f, {1.15f, 0.72f, 0.28f});
        const Quat cr = yaw_quat(0.785398f) * Quat::from_axis_angle({0.0f, 0.0f, 1.0f}, 0.12f + static_cast<float>(side) * 0.06f);
        const EntityId crystal = spawn_box({x, h + 1.42f, z}, {0.82f, 1.46f, 0.82f}, {0.74f, 0.60f, 0.33f}, 0.12f, 0.55f,
                                           {1.90f, 1.25f, 0.46f}, cr);
        (void)crystal;
        crystals_.push_back(PillarCrystal{crystal, {x, h + 1.42f, z}, 1.2f + static_cast<float>(side) * 0.6f,
                                          0.34f, 0.48f, cr});
        // Hanging ornamental lamps.
        (void)spawn_box({x + 1.45f * static_cast<float>(side), 3.2f, z + 0.6f}, {0.30f, 0.30f, 0.30f}, {0.22f, 0.18f, 0.10f},
                        0.2f, 0.5f, {1.35f, 0.86f, 0.32f}, yaw_quat(0.785f));
        (void)spawn_box({x - 1.45f * static_cast<float>(side), 6.8f, z + 0.6f}, {0.26f, 0.26f, 0.26f}, {0.14f, 0.20f, 0.30f},
                        0.2f, 0.5f, {0.20f, 0.82f, 1.30f}, yaw_quat(0.785f));
    }

    // --- Perimeter obelisks with breathing caps ---
    const float obelisk_x[4] = {-17.3f, 17.3f, -17.3f, 17.3f};
    const float obelisk_z[4] = {-6.4f, -6.4f, 6.4f, 6.4f};
    for (int i = 0; i < 4; ++i) {
        const float x = obelisk_x[i];
        const float z = obelisk_z[i];
        (void)spawn_box({x, 0.18f, z}, {1.35f, 0.36f, 1.35f}, mid_stone, 0.26f, 0.65f);
        (void)spawn_box({x, 1.70f, z}, {0.72f, 2.7f, 0.72f}, dark_stone, 0.24f, 0.62f, {0.003f, 0.006f, 0.016f});
        (void)spawn_box({x, 3.18f, z}, {0.36f, 0.36f, 0.36f}, {0.30f, 0.38f, 0.52f}, 0.15f, 0.3f,
                        (i & 1) ? Vec3{1.15f, 0.74f, 0.28f} : Vec3{0.18f, 0.85f, 1.35f}, yaw_quat(0.785f));
    }

    // --- Distant monolith skyline behind the observatory ---
    struct Mono { float x; float z; float w; float h; float d; int tint; };
    const Mono monos[9] = {
        {-27.0f, -35.0f, 4.4f, 18.0f, 4.2f, 0},
        {-18.0f, -41.0f, 3.6f, 25.0f, 3.6f, 1},
        { -7.0f, -47.0f, 5.2f, 14.0f, 4.0f, 0},
        {  5.0f, -46.0f, 3.2f, 20.0f, 3.2f, 1},
        { 15.5f, -42.0f, 4.0f, 27.0f, 4.0f, 0},
        { 25.5f, -36.0f, 4.8f, 17.0f, 4.4f, 1},
        {-36.0f, -27.0f, 3.2f, 12.0f, 3.2f, 1},
        { 36.5f, -28.0f, 3.4f, 13.5f, 3.2f, 0},
        {  0.0f, -56.0f, 8.0f, 10.0f, 5.0f, 2},
    };
    for (const auto& m : monos) {
        const float cy = m.h * 0.5f - 10.0f;
        (void)spawn_box({m.x, cy, m.z}, {m.w, m.h, m.d}, {0.020f, 0.028f, 0.056f}, 0.42f, 0.32f,
                        {0.003f, 0.005f, 0.012f});
        if (m.tint == 0) {
            (void)spawn_box({m.x, cy + m.h * 0.08f, m.z + m.d * 0.5f + 0.05f}, {0.16f, m.h * 0.42f, 0.10f},
                            {0.2f, 0.3f, 0.45f}, 0.2f, 0.2f, {0.20f, 0.85f, 1.45f});
        } else if (m.tint == 1) {
            (void)spawn_box({m.x, cy + m.h * 0.05f, m.z + m.d * 0.5f + 0.05f}, {0.15f, m.h * 0.36f, 0.10f},
                            {0.35f, 0.3f, 0.2f}, 0.2f, 0.2f, {1.25f, 0.78f, 0.30f});
        } else {
            (void)spawn_box({m.x, cy + m.h * 0.5f + 0.25f, m.z}, {m.w * 0.55f, 0.3f, m.d * 0.55f}, {0.2f, 0.25f, 0.35f},
                            0.2f, 0.3f, {0.25f, 0.9f, 1.4f});
        }
    }

    // --- Celestial armillary arc: a tilted constellation arch behind the arena ---
    constexpr int kArcBeads = 41;
    const float arc_start = kPi + 0.58f;
    const float arc_end = 2.0f * kPi - 0.58f;
    for (int i = 0; i < kArcBeads; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kArcBeads - 1);
        const float ang = arc_start + (arc_end - arc_start) * t;
        const bool major = (i % 5 == 0);
        const bool gold = (i % 3) != 0;
        const float sc = major ? 0.60f : 0.22f + 0.07f * static_cast<float>(i % 2);
        const Vec3 col = major ? Vec3{0.76f, 0.64f, 0.40f} : (gold ? Vec3{0.52f, 0.42f, 0.22f} : Vec3{0.24f, 0.42f, 0.56f});
        const Vec3 em = major ? Vec3{2.05f, 1.42f, 0.58f} : (gold ? Vec3{1.15f, 0.76f, 0.28f} : Vec3{0.22f, 0.86f, 1.42f});
        const EntityId bead = spawn_box({0.0f, 10.0f, 0.0f}, {sc, sc, sc}, col, 0.16f, 0.65f, em, yaw_quat(0.785f));
        beads_.push_back(ArmillaryBead{bead, ang, sc, col, em});
    }

    // --- Floating lunar shards orbiting the observatory flanks ---
    for (int i = 0; i < 14; ++i) {
        const float t = static_cast<float>(i) / 13.0f;
        const float ang = (2.66f + t * 4.52f) + (i % 3) * 0.05f; // left flank around the rear to the right
        const float radius = 22.2f + static_cast<float>(i % 4) * 1.35f;
        const float height = 3.4f + static_cast<float>((i * 5) % 7) * 0.82f;
        const float size = 0.42f + static_cast<float>((i * 3) % 5) * 0.12f;
        const Vec3 pos{std::cos(ang) * radius, height, std::sin(ang) * radius};
        const Quat rot = yaw_quat(0.785398f + ang * 0.5f) *
                         Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, 0.34f * static_cast<float>((i % 3) - 1));
        const bool cyan = (i % 4) != 1;
        const EntityId e = spawn_box(pos, {size, size * 1.85f, size}, {0.045f, 0.060f, 0.115f},
                                     0.18f, 0.55f, cyan ? Vec3{0.14f, 0.52f, 0.95f} : Vec3{0.82f, 0.48f, 0.16f}, rot);
        orbit_shards_.push_back(OrbitShard{e, {0.0f, 0.0f, 0.0f}, radius, height, ang,
                                            (i % 2 == 0 ? 1.0f : -1.0f) * (0.028f + 0.007f * static_cast<float>(i % 5)),
                                            static_cast<float>(i) * 0.9f, 0.30f + 0.10f * static_cast<float>(i % 4),
                                            0.16f + 0.04f * static_cast<float>(i % 3), rot});
    }
}

void LunarLoomGame::create_tiles() noexcept {
    tiles_.clear();
    tiles_.reserve(200);
    for (int gz = -kGridHalf; gz <= kGridHalf; ++gz) {
        for (int gx = -kGridHalf; gx <= kGridHalf; ++gx) {
            if (gx * gx + gz * gz > kTileValidR2) continue;
            Tile tile{};
            tile.gx = gx;
            tile.gz = gz;
            tile.center = {static_cast<float>(gx) * kTileSize, 0.0f, static_cast<float>(gz) * kTileSize};
            tile.valid = true;
            tile.variant = static_cast<uint8_t>(((gx + gz) & 1) != 0 ? 1 : 0);
            tile.phase = static_cast<float>((gx * 13 + gz * 7) % 19) * 0.33f;
            const uint32_t idx = static_cast<uint32_t>(tiles_.size());
            tile_index_[gz + kGridHalf][gx + kGridHalf] = static_cast<int>(idx);

            tile.base_ent = spawn_box({tile.center.x, 0.11f, tile.center.z}, {1.88f, 0.22f, 1.88f},
                                      kColObsidian, 0.15f, 0.86f, {0.004f, 0.008f, 0.020f});
            const Vec3 inlay_col = tile.variant ? Vec3{0.14f, 0.28f, 0.42f} : Vec3{0.28f, 0.24f, 0.12f};
            tile.inlay_ent = spawn_box({tile.center.x, 0.245f, tile.center.z}, {0.64f, 0.04f, 0.64f},
                                       inlay_col, 0.16f, 0.35f, tile.variant ? Vec3{0.08f, 0.24f, 0.55f} : Vec3{0.32f, 0.24f, 0.09f},
                                       yaw_quat(0.785398f));
            tiles_.push_back(tile);
        }
    }
    tiles_total_ = static_cast<uint32_t>(tiles_.size());
}

void LunarLoomGame::create_player_entities() noexcept {
    // Lumen Moth: diamond core, two swept light sails, and two orbital rings built from light shards.
    player_core_ = spawn_box({0.0f, 1.1f, 8.0f}, {0.64f, 0.98f, 0.64f}, {0.95f, 0.88f, 0.74f}, 0.14f, 0.55f,
                             {2.85f, 2.20f, 1.45f}, yaw_quat(0.785398f));
    player_wing_l_ = spawn_box({-0.65f, 1.08f, 8.0f}, {0.16f, 0.62f, 1.05f}, {0.88f, 0.82f, 0.68f}, 0.18f, 0.5f,
                               {1.45f, 1.18f, 0.72f}, yaw_quat(0.55f));
    player_wing_r_ = spawn_box({0.65f, 1.08f, 8.0f}, {0.16f, 0.62f, 1.05f}, {0.88f, 0.82f, 0.68f}, 0.18f, 0.5f,
                               {1.45f, 1.18f, 0.72f}, yaw_quat(-0.55f));

    for (int i = 0; i < 8; ++i) {
        const bool cyan = i < 8; // ring A = cyan shards, ring B = gold shards
        const Vec3 col = cyan ? Vec3{0.64f, 0.82f, 0.95f} : Vec3{0.86f, 0.76f, 0.56f};
        const Vec3 em = cyan ? Vec3{0.34f, 1.45f, 2.10f} : Vec3{1.80f, 1.25f, 0.52f};
        player_ring_parts_[static_cast<size_t>(i)] = spawn_box({0.0f, 1.1f + 0.16f, 8.0f},
                                                               cyan ? Vec3{0.34f, 0.10f, 0.12f} : Vec3{0.28f, 0.09f, 0.10f},
                                                               col, 0.16f, 0.85f, em, yaw_quat(0.785f));
    }

    // Four transparent light ticks form the mouse reticle.
    for (int i = 0; i < 4; ++i) {
        reticle_parts_[static_cast<size_t>(i)] = spawn_box({0.0f, 0.31f, 8.0f}, {0.22f, 0.055f, 0.16f},
                                                           {0.62f, 0.86f, 1.0f}, 0.2f, 0.2f, {0.45f, 1.45f, 2.15f},
                                                           yaw_quat(0.785f), 0, 0.66f);
        set_visible(reticle_parts_[static_cast<size_t>(i)], false);
    }
}

void LunarLoomGame::create_rifts() noexcept {
    for (auto& rift : rifts_) {
        rift.active = false;
        rift.core = spawn_box({0.0f, -20.0f, 0.0f}, {1.05f, 1.35f, 1.05f}, {0.16f, 0.05f, 0.24f}, 0.22f, 0.55f,
                              {0.85f, 0.14f, 0.72f}, yaw_quat(0.785f));
        rift.shard_a = spawn_box({0.0f, -20.0f, 0.0f}, {0.40f, 0.72f, 0.40f}, {0.32f, 0.14f, 0.42f}, 0.18f, 0.4f,
                                 {1.95f, 0.36f, 1.45f}, yaw_quat(0.785f));
        rift.shard_b = spawn_box({0.0f, -20.0f, 0.0f}, {0.32f, 0.58f, 0.32f}, {0.28f, 0.14f, 0.36f}, 0.18f, 0.4f,
                                 {1.65f, 0.32f, 1.30f}, yaw_quat(0.785f));
        set_visible(rift.core, false);
        set_visible(rift.shard_a, false);
        set_visible(rift.shard_b, false);
        for (auto& h : rift.halo) {
            h = spawn_box({0.0f, -20.0f, 0.0f}, {0.28f, 0.50f, 0.28f}, {0.42f, 0.18f, 0.56f}, 0.18f, 0.45f,
                          {1.75f, 0.28f, 1.55f}, yaw_quat(0.785f));
            set_visible(h, false);
        }
    }
    for (auto& part : boss_ring_parts_) {
        part = spawn_box({0.0f, -20.0f, 0.0f}, {0.54f, 0.82f, 0.54f}, {0.50f, 0.22f, 0.62f}, 0.16f, 0.55f,
                         {2.10f, 0.32f, 1.50f}, yaw_quat(0.785f));
        set_visible(part, false);
    }
}

void LunarLoomGame::create_fx_pool() noexcept {
    for (auto& ring : rings_) {
        ring.active = false;
        for (size_t k = 0; k < ShockRing::kSegments; ++k) {
            ring.parts[k] = spawn_box({0.0f, 0.32f, 0.0f}, {0.3f, 0.12f, 0.12f}, {1.0f, 0.86f, 0.56f}, 0.15f, 0.1f,
                                      {2.2f, 1.55f, 0.75f}, yaw_quat(0.785f), 0, 0.78f);
            set_visible(ring.parts[k], false);
        }
    }
    float_texts_.reserve(16);
}

void LunarLoomGame::install_render_callbacks() noexcept {
    auto& ren = engine_.renderer();
    ren.set_hdr_background_callback([this](rhi::RhiDevice& dev, rhi::RhiTextureHandle hdr, uint32_t w, uint32_t h) -> bool {
        return sky_.render(dev, hdr, cam_, w, h, overall_clock_, energy_pulse_, sky_flash_);
    });
    ren.set_hdr_overlay_callback([this](rhi::RhiDevice& dev, rhi::RhiTextureHandle hdr, rhi::RhiTextureHandle depth,
                                        const Mat4& vp, const Vec3& cam_right, const Vec3& cam_up) {
        auto& r = engine_.renderer();
        r.particles().set_shockwave(particle_shock_);
        r.particles().step_and_render(dev, hdr, depth, vp, cam_right, cam_up, std::clamp(last_game_dt_, 0.001f, 0.05f));
        particle_shock_.radius = 0.0f;
        particle_shock_.strength = 0.0f;
    });
}

} // namespace moonlite::lunar_loom
