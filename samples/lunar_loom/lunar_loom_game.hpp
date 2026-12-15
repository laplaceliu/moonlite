#pragma once

#include "lunar_sky.hpp"

#include "moonlite/runtime/engine.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace moonlite::lunar_loom {

enum class Phase : uint8_t {
    Attract = 0,
    Intro = 1,
    Playing = 2,
    RoundClear = 3,
    Victory = 4,
    GameOver = 5,
};

enum class EnemyKind : uint8_t {
    Wisp = 0,
    Lancer = 1,
    Shade = 2,
    Sovereign = 3,
};

struct RoundConfig {
    const char* chapter_zh;
    const char* title_zh;
    const char* title_en;
    const char* numeral;
    const char* tagline_zh;
    float target_ratio;
    int rift_count;
    int max_enemies;
    float spawn_interval;
    int initial_enemies;
    float lancer_chance;
    float shade_chance;
    float speed_scale;
    bool spawn_boss;
};

struct LunarLoomSummary {
    Phase phase{Phase::Attract};
    int round{0};
    uint32_t score{0};
    uint32_t tiles_claimed{0};
    uint32_t loops_closed{0};
    uint32_t enemies_slain{0};
    uint32_t max_combo{1};
    uint32_t hits_taken{0};
    uint32_t peak_entities{0};
    uint32_t peak_particles{0};
    uint32_t peak_lights{0};
    float elapsed_sec{0.0f};
    float purified_ratio{0.0f};
    bool victory{false};
    char rank{'-'};
    double fps{60.0};
    uint32_t draw_calls{0};
};

// 《月织：镜渊回响 / LUNAR LOOM: Echoes of the Mirror Abyss》
// A moonlit arena-weaving action game: draw ribbons of light around the Umbra,
// close loops to reclaim the obsidian mirror and restore the eclipse.
class LunarLoomGame {
public:
    explicit LunarLoomGame(MoonLiteEngine& engine) noexcept : engine_(engine) {}

    VoidResult initialize() noexcept;
    void update_and_render(float real_dt_seconds, const platform::InputSnapshot& host_input) noexcept;

    // Deterministic headless driver used by Node.js WASM verification (no GPU required).
    void run_headless_selftest(int frames) noexcept;
    platform::InputSnapshot compute_autopilot_input() noexcept;

    // Optional external start (used by native CLI --autoplay / tests).
    void start_run() noexcept;

    const LunarLoomSummary& summary() const noexcept { return summary_; }

private:
    struct Tile {
        int gx{0};
        int gz{0};
        Vec3 center{};
        bool valid{false};
        bool purified{false};
        float glow{0.0f};
        float delay{0.0f};
        float pulse{0.0f};
        float phase{0.0f};
        uint8_t variant{0};
        EntityId base_ent{EntityId::null()};
        EntityId inlay_ent{EntityId::null()};
    };

    struct TrailNode {
        int gx{0};
        int gz{0};
        EntityId bar_ent{EntityId::null()};
        EntityId joint_ent{EntityId::null()};
    };

    struct Enemy {
        EnemyKind kind{EnemyKind::Wisp};
        bool active{false};
        Vec3 pos{};
        Vec3 vel{};
        Vec3 knock{};
        Vec3 lunge_dir{};
        float hp{1.0f};
        float max_hp{1.0f};
        float radius{0.75f};
        float speed{4.0f};
        float height{0.95f};
        float phase{0.0f};
        float spawn_t{0.0f};
        float flash{0.0f};
        float cut_cd{0.0f};
        float lunge_cd{0.0f};
        float lunge_t{0.0f};
        float stun{0.0f};
        float burn_t{0.0f};
        float ember_t{0.0f};
        float corrupt_cd{7.0f};
        float seed{0.0f};
        EntityId body{EntityId::null()};
        EntityId eye{EntityId::null()};
        std::array<EntityId, 3> extra{EntityId::null(), EntityId::null(), EntityId::null()};
        std::array<float, 3> extra_phase{0.0f, 0.0f, 0.0f};
    };

    struct Rift {
        bool active{false};
        Vec3 pos{};
        int gx{0};
        int gz{0};
        float phase{0.0f};
        float spawn_cd{0.0f};
        float flash{0.0f};
        EntityId core{EntityId::null()};
        EntityId shard_a{EntityId::null()};
        EntityId shard_b{EntityId::null()};
        std::array<EntityId, 8> halo{};
    };

    struct ShockRing {
        static constexpr size_t kSegments = 12;
        bool active{false};
        std::array<EntityId, kSegments> parts{};
        Vec3 center{};
        float age{0.0f};
        float duration{0.55f};
        float start_radius{0.8f};
        float end_radius{6.0f};
        float r{1.0f};
        float g{0.8f};
        float b{0.5f};
        float light_radius{0.0f};
        float light_intensity{0.0f};
    };

    struct FloatText {
        std::string text;
        Vec3 world{};
        float age{0.0f};
        float life{1.0f};
        float scale{1.0f};
        float r{1.0f};
        float g{0.9f};
        float b{0.7f};
    };

    struct OrbitShard {
        EntityId ent{EntityId::null()};
        Vec3 center{};
        float radius{22.0f};
        float height{5.0f};
        float angle0{0.0f};
        float angular_speed{0.12f};
        float bob_phase{0.0f};
        float bob_amp{0.5f};
        float spin{0.25f};
        Quat base_rot{Quat::identity()};
    };

    struct PillarCrystal {
        EntityId ent{EntityId::null()};
        Vec3 base{};
        float phase{0.0f};
        float bob{0.28f};
        float spin{0.5f};
        Quat base_rot{Quat::identity()};
    };

    struct ArmillaryBead {
        EntityId ent{EntityId::null()};
        float angle{0.0f};
        float scale{0.35f};
        Vec3 base_color{};
        Vec3 emissive{};
    };

    // ---- Initialization / world ----
    void load_font() noexcept;
    void create_world_geometry() noexcept;
    void create_tiles() noexcept;
    void create_player_entities() noexcept;
    void create_rifts() noexcept;
    void create_fx_pool() noexcept;
    void install_render_callbacks() noexcept;
    EntityId spawn_box(const Vec3& pos, const Vec3& scale, const Vec3& color, float roughness,
                       float metallic, const Vec3& emissive = {0.0f, 0.0f, 0.0f},
                       const Quat& rot = Quat::identity(), uint32_t mesh_id = 0,
                       float alpha = 1.0f, uint32_t material_id = 0) noexcept;
    void set_transform(EntityId id, const Vec3& pos, const Vec3& scale,
                       const Quat& rot = Quat::identity()) noexcept;
    void set_material(EntityId id, const Vec3& color, float roughness, float metallic,
                      const Vec3& emissive, float alpha = 1.0f) noexcept;
    void set_visible(EntityId id, bool visible) noexcept;
    void destroy_entity(EntityId id) noexcept;

    // ---- Run / round flow ----
    void poll_js_requests() noexcept;
    void begin_round(int round_index) noexcept;
    void spawn_round_actors() noexcept;
    void finish_round() noexcept;
    void trigger_victory() noexcept;
    void trigger_game_over() noexcept;
    void send_result(bool win) noexcept;
    char compute_rank() const noexcept;
    void prepare_attract() noexcept;
    void update_attract(float dt) noexcept;

    // ---- Gameplay ----
    void update_playing(float dt, const platform::InputSnapshot& in) noexcept;
    void update_player(float dt, const platform::InputSnapshot& in) noexcept;
    void update_camera_input(float dt, const platform::InputSnapshot& in) noexcept;
    void start_weave() noexcept;
    void cancel_trail(bool severed, bool sparkle) noexcept;
    void trail_enter_cell(int gx, int gz) noexcept;
    void advance_trail_to_cell(int tgx, int tgz) noexcept;
    void close_loop(size_t start_index, int cross_gx, int cross_gz) noexcept;
    void trigger_pulse() noexcept;
    void trigger_dash() noexcept;
    void hurt_player(float damage, const Vec3& from_dir) noexcept;
    void update_enemies(float dt) noexcept;
    void update_rifts(float dt) noexcept;
    void spawn_enemy(EnemyKind kind, const Vec3& pos, int rift_index, float spawn_delay) noexcept;
    Enemy* find_free_enemy_slot() noexcept;
    Enemy* find_boss() noexcept;
    void kill_enemy(Enemy& e, bool by_loop, bool award_score) noexcept;
    void boss_corrupt_pulse(Enemy& boss) noexcept;
    void relocate_rift(Rift& rift) noexcept;

    // ---- Visuals ----
    void update_tiles(float dt, float time_abs) noexcept;
    void update_trail_visuals(float dt) noexcept;
    void update_player_visuals(float dt) noexcept;
    void update_enemy_visuals(float dt) noexcept;
    void update_rift_visuals(float dt) noexcept;
    void update_decor(float dt, float time_abs) noexcept;
    void update_fx(float dt) noexcept;
    void update_camera(float dt, const platform::InputSnapshot& in) noexcept;
    void update_scene_fx(float dt, const platform::InputSnapshot& in) noexcept;
    void submit_lights(float dt) noexcept;
    void emit_ring(const Vec3& center, float start_radius, float end_radius, float duration,
                   const Vec3& color, float light_intensity) noexcept;
    void add_float_text(const std::string& text, const Vec3& world, float scale,
                        float r, float g, float b) noexcept;
    void update_float_texts(float dt) noexcept;
    void draw_hud(const platform::InputSnapshot& in) noexcept;
    void draw_banner() noexcept;
    void draw_bar(float x, float y, float w, float h, float fill, const Vec3& fill_color,
                  float r_bg, float g_bg, float b_bg, float a_bg) noexcept;

    // ---- Math / queries ----
    bool cell_in_bounds(int gx, int gz) const noexcept;
    int cell_index(int gx, int gz) const noexcept;
    int world_to_cell(float x, float z, int& out_gx, int& out_gz) const noexcept;
    Vec3 cell_center(int gx, int gz) const noexcept;
    bool is_purified_at(const Vec3& pos) const noexcept;
    uint32_t count_alive_enemies() const noexcept;
    uint32_t pick_random_dark_cell(float min_dist_from_player, float min_dist_from_others, int& out_gx, int& out_gz) noexcept;
    float rand01() noexcept;
    float rand_range(float a, float b) noexcept;
    void project_to_screen(const Vec3& world, float& out_x, float& out_y) const noexcept;
    const RoundConfig& round_config() const noexcept;

    // ---- JS bridges ----
    void js_sfx(const char* name, double value = 0.0) noexcept;
    void js_set_music(int level) noexcept;
    void js_hide_result() noexcept;

    MoonLiteEngine& engine_;
    LunarSkyPass sky_;

    std::array<EntityId, 8> player_ring_parts_{};
    std::array<EntityId, 4> reticle_parts_{};
    std::array<EntityId, 12> boss_ring_parts_{};
    std::vector<EntityId> floor_ring_ents_{};

    // Phase / run state
    Phase phase_{Phase::Attract};
    int round_{0};
    float phase_timer_{0.0f};
    float slowmo_{1.0f};
    float slowmo_timer_{0.0f};
    float total_time_{0.0f};
    float attract_t_{0.0f};
    float attract_pulse_t_{0.0f};
    float ambient_emit_t_{0.0f};
    float run_time_{0.0f};
    float round_time_{0.0f};
    float overall_clock_{0.0f};
    uint32_t score_{0};
    int combo_{1};
    int max_combo_{1};
    float combo_timer_{0.0f};
    float hp_{100.0f};
    float energy_{160.0f};
    float energy_regen_delay_{0.0f};
    uint32_t loops_closed_{0};
    uint32_t enemies_slain_{0};
    uint32_t total_tiles_claimed_{0};
    uint32_t hits_taken_{0};
    uint32_t round_bonus_{0};
    char rank_{'-'};
    bool victory_{false};
    bool result_sent_{false};
    bool headless_selftest_{false};
    bool autopilot_invincible_{false};
    bool auto_pilot_{false};
    int auto_stage_{0};
    int auto_loop_idx_{0};
    int auto_waypoint_{0};
    uint32_t auto_last_loops_{0};
    int auto_last_round_{-1};
    float auto_retry_t_{0.0f};
    uint32_t rng_state_{0x6C8E9CF5u};

    // Player
    Vec3 player_pos_{0.0f, 0.95f, 8.0f};
    Vec3 player_vel_{};
    Vec3 player_facing_{0.0f, 0.0f, -1.0f};
    Vec3 dash_dir_{0.0f, 0.0f, -1.0f};
    Vec3 cam_focus_{0.0f, 0.0f, 6.0f};
    Vec3 mouse_world_{0.0f, 0.3f, 8.0f};
    float dash_t_{0.0f};
    float dash_cd_{0.0f};
    float pulse_cd_{0.0f};
    float invuln_{0.0f};
    float player_bob_{0.0f};
    float emit_t_{0.0f};
    float player_spin_{0.0f};
    EntityId player_core_{EntityId::null()};
    EntityId player_wing_l_{EntityId::null()};
    EntityId player_wing_r_{EntityId::null()};
    bool prev_fire_down_{false};

    // Trail / weaving
    bool weaving_{false};
    int last_gx_{0};
    int last_gz_{0};
    float weave_sfx_t_{0.0f};
    float sever_ui_t_{0.0f};
    float energy_warn_t_{0.0f};
    std::vector<TrailNode> trail_;

    // Tiles
    std::vector<Tile> tiles_;
    int tile_index_[15][15]{};
    uint32_t tiles_total_{0};
    uint32_t tiles_purified_{0};

    // Actors
    std::vector<Enemy> enemies_;
    std::array<Rift, 3> rifts_{};
    std::array<ShockRing, 12> rings_{};
    std::vector<FloatText> float_texts_;
    std::vector<OrbitShard> orbit_shards_;
    std::vector<PillarCrystal> crystals_;
    std::vector<ArmillaryBead> beads_;
    int active_rifts_{0};

    // FX state
    float chromatic_{0.0f};
    float screen_shock_t_{0.0f};
    float screen_shock_duration_{0.40f};
    float screen_shock_radius_{0.0f};
    float screen_shock_strength_{0.0f};
    float screen_shock_u_{0.5f};
    float screen_shock_v_{0.55f};
    float sky_flash_{0.0f};
    float energy_pulse_{0.0f};
    float shake_{0.0f};
    float damage_vignette_{0.0f};
    float combo_flash_{0.0f};
    float round_banner_t_{0.0f};
    float round_banner_duration_{2.0f};
    float start_freeze_t_{0.0f};
    render::ParticleShockwave particle_shock_{};

    // Camera
    render::CameraState cam_{};
    Vec3 cam_right_{1.0f, 0.0f, 0.0f};
    Vec3 cam_up_{0.0f, 1.0f, 0.0f};
    Vec3 cam_fwd_{0.0f, 0.0f, -1.0f};
    Vec3 cam_pos_smooth_{0.0f, 11.0f, 24.0f};
    Vec3 cam_target_smooth_{0.0f, 0.8f, 0.0f};

    // Telemetry
    float last_dt_{0.016f};
    float last_game_dt_{0.016f};
    float fps_smooth_{60.0f};
    LunarLoomSummary summary_{};
    uint32_t frame_counter_{0};
    float js_music_level_{-1.0f};
    uint32_t last_audio_state_{0};
};

} // namespace moonlite::lunar_loom
