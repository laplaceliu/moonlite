#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::navmesh {

// Lightweight Recast/Detour-style navigation mesh for the MoonLite runtime.
// Built from a walkable heightfield (or rasterized triangles + obstacle boxes),
// queried with 8-connected A* and greedy line-of-sight string pulling.
struct NavMeshConfig {
    float cell_size{1.0f};
    float cell_height{0.25f};
    float agent_radius{0.4f};
    float agent_height{1.8f};
    float max_slope_deg{45.0f};
};

struct NavMeshObstacle {
    Vec3 min{0.0f, 0.0f, 0.0f};
    Vec3 max{0.0f, 0.0f, 0.0f};
    bool blocked{true};
};

struct NavMeshBuildInput {
    Vec3 bounds_min{0.0f, 0.0f, 0.0f};
    Vec3 bounds_max{16.0f, 0.0f, 16.0f};
    float default_ground_y{0.0f};
    std::vector<NavMeshObstacle> obstacles;
    // Optional triangle terrain source (positions + indices). Triangles with a slope
    // steeper than config.max_slope_deg are ignored; their cells remain non-walkable.
    std::vector<Vec3> vertices;
    std::vector<uint32_t> indices;
    bool rasterize_terrain{false};
};

struct NavPathPoint {
    Vec3 position{0.0f, 0.0f, 0.0f};
    uint32_t cell_x{0};
    uint32_t cell_z{0};
};

struct NavPath {
    bool valid{false};
    std::vector<NavPathPoint> points;
    float length{0.0f};
};

class NavMesh {
public:
    NavMesh() noexcept = default;

    static Result<NavMesh> build(const NavMeshBuildInput& input,
                                 const NavMeshConfig& config = {}) noexcept;

    // Direct grid builder: blocked[i] != 0 marks cell non-walkable.
    static Result<NavMesh> build_from_grid(uint32_t width, uint32_t depth,
                                           float cell_size,
                                           std::span<const uint8_t> blocked,
                                           float origin_x = 0.0f,
                                           float origin_z = 0.0f) noexcept;

    uint32_t width() const noexcept { return width_; }
    uint32_t depth() const noexcept { return depth_; }
    float cell_size() const noexcept { return config_.cell_size; }
    float origin_x() const noexcept { return origin_x_; }
    float origin_z() const noexcept { return origin_z_; }
    const NavMeshConfig& config() const noexcept { return config_; }

    bool is_walkable(uint32_t x, uint32_t z) const noexcept;
    bool world_to_cell(const Vec3& world, uint32_t& out_x, uint32_t& out_z) const noexcept;
    Vec3 cell_to_world(uint32_t x, uint32_t z) const noexcept;
    float cell_height(uint32_t x, uint32_t z) const noexcept;

    // Projects a world position onto the nearest walkable cell within max_radius cells.
    bool nearest_walkable(const Vec3& world, Vec3& out_world, uint32_t max_radius = 8) const noexcept;

    // A* over walkable cells with corner-safe diagonal moves, then greedy string pulling.
    NavPath find_path(const Vec3& start, const Vec3& end) const noexcept;

    // Walkable grid line-of-sight test between two cell centers.
    bool line_of_sight(uint32_t ax, uint32_t az, uint32_t bx, uint32_t bz) const noexcept;

    size_t walkable_cells() const noexcept { return walkable_count_; }

private:
    uint32_t index(uint32_t x, uint32_t z) const noexcept { return z * width_ + x; }
    bool in_bounds(int x, int z) const noexcept {
        return x >= 0 && z >= 0 && static_cast<uint32_t>(x) < width_ &&
               static_cast<uint32_t>(z) < depth_;
    }

    NavMeshConfig config_{};
    uint32_t width_{0};
    uint32_t depth_{0};
    float origin_x_{0.0f};
    float origin_z_{0.0f};
    std::vector<uint8_t> walkable_;
    std::vector<float> heights_;
    size_t walkable_count_{0};
};

} // namespace moonlite::navmesh
