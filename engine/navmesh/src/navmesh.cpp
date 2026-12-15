#include "moonlite/navmesh/navmesh.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <vector>

namespace moonlite::navmesh {

namespace {

constexpr float kSqrt2 = 1.41421356237f;
constexpr uint32_t kMaxGridDim = 512;

uint64_t pack_cell(uint32_t x, uint32_t z) noexcept {
    return (static_cast<uint64_t>(z) << 32) | static_cast<uint64_t>(x);
}

bool barycentric_2d(float px, float pz,
                    float ax, float az, float bx, float bz, float cx, float cz,
                    float& u, float& v) noexcept {
    const float v0x = bx - ax, v0z = bz - az;
    const float v1x = cx - ax, v1z = cz - az;
    const float v2x = px - ax, v2z = pz - az;
    const float den = v0x * v1z - v1x * v0z;
    if (std::fabs(den) < 1e-6f) return false;
    u = (v2x * v1z - v1x * v2z) / den;
    v = (v0x * v2z - v2x * v0z) / den;
    return u >= -1e-4f && v >= -1e-4f && (u + v) <= 1.0001f;
}

} // namespace

bool NavMesh::is_walkable(uint32_t x, uint32_t z) const noexcept {
    if (x >= width_ || z >= depth_) return false;
    return walkable_[index(x, z)] != 0;
}

bool NavMesh::world_to_cell(const Vec3& world, uint32_t& out_x, uint32_t& out_z) const noexcept {
    if (width_ == 0 || depth_ == 0) return false;
    const float fx = (world.x - origin_x_) / config_.cell_size;
    const float fz = (world.z - origin_z_) / config_.cell_size;
    if (fx < 0.0f || fz < 0.0f) return false;
    const uint32_t x = static_cast<uint32_t>(fx);
    const uint32_t z = static_cast<uint32_t>(fz);
    if (x >= width_ || z >= depth_) return false;
    out_x = x;
    out_z = z;
    return true;
}

Vec3 NavMesh::cell_to_world(uint32_t x, uint32_t z) const noexcept {
    return Vec3{origin_x_ + (static_cast<float>(x) + 0.5f) * config_.cell_size,
                cell_height(x, z),
                origin_z_ + (static_cast<float>(z) + 0.5f) * config_.cell_size};
}

float NavMesh::cell_height(uint32_t x, uint32_t z) const noexcept {
    if (x >= width_ || z >= depth_) return 0.0f;
    return heights_[index(x, z)];
}

bool NavMesh::nearest_walkable(const Vec3& world, Vec3& out_world,
                               uint32_t max_radius) const noexcept {
    if (width_ == 0 || depth_ == 0) return false;
    int cx = static_cast<int>(std::floor((world.x - origin_x_) / config_.cell_size));
    int cz = static_cast<int>(std::floor((world.z - origin_z_) / config_.cell_size));
    cx = std::clamp(cx, 0, static_cast<int>(width_) - 1);
    cz = std::clamp(cz, 0, static_cast<int>(depth_) - 1);
    if (is_walkable(static_cast<uint32_t>(cx), static_cast<uint32_t>(cz))) {
        out_world = cell_to_world(static_cast<uint32_t>(cx), static_cast<uint32_t>(cz));
        return true;
    }

    const int radius = static_cast<int>(max_radius);
    float best_d2 = std::numeric_limits<float>::max();
    bool found = false;
    uint32_t best_x = 0, best_z = 0;
    const int min_x = std::max(0, cx - radius);
    const int max_x = std::min(static_cast<int>(width_) - 1, cx + radius);
    const int min_z = std::max(0, cz - radius);
    const int max_z = std::min(static_cast<int>(depth_) - 1, cz + radius);
    for (int z = min_z; z <= max_z; ++z) {
        for (int x = min_x; x <= max_x; ++x) {
            if (!is_walkable(static_cast<uint32_t>(x), static_cast<uint32_t>(z))) continue;
            const Vec3 p = cell_to_world(static_cast<uint32_t>(x), static_cast<uint32_t>(z));
            const float dx = p.x - world.x;
            const float dz = p.z - world.z;
            const float d2 = dx * dx + dz * dz;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_x = static_cast<uint32_t>(x);
                best_z = static_cast<uint32_t>(z);
                found = true;
            }
        }
    }
    if (found) out_world = cell_to_world(best_x, best_z);
    return found;
}

bool NavMesh::line_of_sight(uint32_t ax, uint32_t az,
                            uint32_t bx, uint32_t bz) const noexcept {
    if (!is_walkable(ax, az) || !is_walkable(bx, bz)) return false;
    int x0 = static_cast<int>(ax), z0 = static_cast<int>(az);
    const int x1 = static_cast<int>(bx), z1 = static_cast<int>(bz);
    const int dx = std::abs(x1 - x0);
    const int dz = std::abs(z1 - z0);
    const int sx = x0 < x1 ? 1 : -1;
    const int sz = z0 < z1 ? 1 : -1;
    int err = dx - dz;
    while (true) {
        if (!is_walkable(static_cast<uint32_t>(x0), static_cast<uint32_t>(z0))) return false;
        if (x0 == x1 && z0 == z1) return true;
        const int e2 = 2 * err;
        const bool step_x = e2 > -dz;
        const bool step_z = e2 < dx;
        const int nx = x0 + (step_x ? sx : 0);
        const int nz = z0 + (step_z ? sz : 0);
        if (step_x && step_z) {
            if (!is_walkable(static_cast<uint32_t>(nx), static_cast<uint32_t>(z0)) ||
                !is_walkable(static_cast<uint32_t>(x0), static_cast<uint32_t>(nz))) {
                return false;
            }
        }
        if (step_x) { err -= dz; x0 = nx; }
        if (step_z) { err += dx; z0 = nz; }
    }
}

NavPath NavMesh::find_path(const Vec3& start, const Vec3& end) const noexcept {
    NavPath path;
    if (width_ == 0 || depth_ == 0) return path;

    Vec3 snapped_start{}, snapped_end{};
    if (!nearest_walkable(start, snapped_start)) return path;
    if (!nearest_walkable(end, snapped_end)) return path;

    uint32_t sx = 0, sz = 0, gx = 0, gz = 0;
    if (!world_to_cell(snapped_start, sx, sz) || !world_to_cell(snapped_end, gx, gz)) return path;

    if (sx == gx && sz == gz) {
        path.valid = true;
        path.points.push_back(NavPathPoint{snapped_start, sx, sz});
        return path;
    }

    struct OpenNode {
        float f{0.0f};
        uint64_t id{0};
        bool operator<(const OpenNode& o) const noexcept { return f > o.f; }
    };

    const size_t total = static_cast<size_t>(width_) * depth_;
    std::vector<float> g_score(total, std::numeric_limits<float>::infinity());
    std::vector<int32_t> came_from(total, -1);
    std::vector<uint8_t> closed(total, 0);
    std::priority_queue<OpenNode> open;

    auto heuristic = [&](uint32_t x, uint32_t z) noexcept {
        const float dx = std::fabs(static_cast<float>(int(x) - int(gx)));
        const float dz = std::fabs(static_cast<float>(int(z) - int(gz)));
        const float mn = std::min(dx, dz);
        const float mx = std::max(dx, dz);
        return (mx - mn) + kSqrt2 * mn;
    };

    const uint32_t start_idx = index(sx, sz);
    const uint32_t goal_idx = index(gx, gz);
    g_score[start_idx] = 0.0f;
    open.push(OpenNode{heuristic(sx, sz), pack_cell(sx, sz)});

    static constexpr int kDx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
    static constexpr int kDz[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    bool found = false;

    while (!open.empty()) {
        const OpenNode cur = open.top();
        open.pop();
        const uint32_t cx = static_cast<uint32_t>(cur.id & 0xFFFFFFFFu);
        const uint32_t cz = static_cast<uint32_t>(cur.id >> 32);
        const uint32_t cidx = index(cx, cz);
        if (closed[cidx]) continue;
        closed[cidx] = 1;
        if (cidx == goal_idx) {
            found = true;
            break;
        }
        for (int d = 0; d < 8; ++d) {
            const int nx = static_cast<int>(cx) + kDx[d];
            const int nz = static_cast<int>(cz) + kDz[d];
            if (!in_bounds(nx, nz)) continue;
            const uint32_t ux = static_cast<uint32_t>(nx), uz = static_cast<uint32_t>(nz);
            if (!is_walkable(ux, uz)) continue;
            if (d >= 4) {
                if (!is_walkable(cx + static_cast<uint32_t>(kDx[d]), cz) ||
                    !is_walkable(cx, cz + static_cast<uint32_t>(kDz[d]))) {
                    continue;
                }
            }
            const uint32_t nidx = index(ux, uz);
            if (closed[nidx]) continue;
            const float step_cost = (d >= 4) ? kSqrt2 : 1.0f;
            const float tentative = g_score[cidx] + step_cost;
            if (tentative < g_score[nidx]) {
                g_score[nidx] = tentative;
                came_from[nidx] = static_cast<int32_t>(cidx);
                open.push(OpenNode{tentative + heuristic(ux, uz), pack_cell(ux, uz)});
            }
        }
    }
    if (!found) return path;

    std::vector<uint32_t> cells;
    for (int32_t at = static_cast<int32_t>(goal_idx); at >= 0; at = came_from[static_cast<size_t>(at)]) {
        cells.push_back(static_cast<uint32_t>(at));
        if (static_cast<uint32_t>(at) == start_idx) break;
    }
    std::reverse(cells.begin(), cells.end());
    if (cells.empty() || cells.front() != start_idx) return path;

    std::vector<uint32_t> waypoint_cells;
    waypoint_cells.push_back(cells.front());
    size_t anchor = 0;
    while (anchor + 1 < cells.size()) {
        size_t farthest = anchor + 1;
        const uint32_t ax = cells[anchor] % width_;
        const uint32_t az = cells[anchor] / width_;
        for (size_t j = cells.size(); j-- > anchor + 2;) {
            const uint32_t bx = cells[j] % width_;
            const uint32_t bz = cells[j] / width_;
            if (line_of_sight(ax, az, bx, bz)) {
                farthest = j;
                break;
            }
        }
        if (farthest == anchor) ++farthest;
        waypoint_cells.push_back(cells[farthest]);
        anchor = farthest;
    }

    path.points.reserve(waypoint_cells.size());
    for (size_t i = 0; i < waypoint_cells.size(); ++i) {
        const uint32_t cx = waypoint_cells[i] % width_;
        const uint32_t cz = waypoint_cells[i] / width_;
        Vec3 p = cell_to_world(cx, cz);
        if (i == 0) {
            p.x = snapped_start.x;
            p.z = snapped_start.z;
            p.y = cell_height(cx, cz);
        } else if (i + 1 == waypoint_cells.size()) {
            p.x = snapped_end.x;
            p.z = snapped_end.z;
            p.y = cell_height(cx, cz);
        }
        path.points.push_back(NavPathPoint{p, cx, cz});
    }
    for (size_t i = 1; i < path.points.size(); ++i) {
        const Vec3 d = path.points[i].position - path.points[i - 1].position;
        path.length += std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    }
    path.valid = true;
    return path;
}

Result<NavMesh> NavMesh::build_from_grid(uint32_t width, uint32_t depth,
                                         float cell_size,
                                         std::span<const uint8_t> blocked,
                                         float origin_x,
                                         float origin_z) noexcept {
    if (width == 0 || depth == 0 || width > kMaxGridDim || depth > kMaxGridDim) {
        return make_error(ErrorCode::InvalidArgument, "navmesh grid dimensions invalid");
    }
    if (!(cell_size > 0.0f) || std::isnan(cell_size)) {
        return make_error(ErrorCode::InvalidArgument, "navmesh cell_size must be positive");
    }
    const size_t total = static_cast<size_t>(width) * depth;
    if (blocked.size() != total) {
        return make_error(ErrorCode::InvalidArgument, "navmesh blocked grid size mismatch");
    }
    NavMesh mesh;
    mesh.config_.cell_size = cell_size;
    mesh.width_ = width;
    mesh.depth_ = depth;
    mesh.origin_x_ = origin_x;
    mesh.origin_z_ = origin_z;
    mesh.walkable_.resize(total);
    mesh.heights_.assign(total, 0.0f);
    mesh.walkable_count_ = 0;
    for (size_t i = 0; i < total; ++i) {
        mesh.walkable_[i] = blocked[i] == 0 ? 1u : 0u;
        if (mesh.walkable_[i]) ++mesh.walkable_count_;
    }
    return mesh;
}

Result<NavMesh> NavMesh::build(const NavMeshBuildInput& input,
                               const NavMeshConfig& config) noexcept {
    if (!(config.cell_size > 0.0f) || !(config.cell_height > 0.0f) ||
        std::isnan(config.cell_size) || std::isnan(config.cell_height)) {
        return make_error(ErrorCode::InvalidArgument, "navmesh config values invalid");
    }
    const float span_x = input.bounds_max.x - input.bounds_min.x;
    const float span_z = input.bounds_max.z - input.bounds_min.z;
    if (!(span_x > 0.0f) || !(span_z > 0.0f)) {
        return make_error(ErrorCode::InvalidArgument, "navmesh bounds must be non-empty");
    }
    const uint32_t width = static_cast<uint32_t>(std::ceil(span_x / config.cell_size));
    const uint32_t depth = static_cast<uint32_t>(std::ceil(span_z / config.cell_size));
    if (width == 0 || depth == 0 || width > kMaxGridDim || depth > kMaxGridDim) {
        return make_error(ErrorCode::InvalidArgument, "navmesh grid too large");
    }

    const size_t total = static_cast<size_t>(width) * depth;
    NavMesh mesh;
    mesh.config_ = config;
    mesh.width_ = width;
    mesh.depth_ = depth;
    mesh.origin_x_ = input.bounds_min.x;
    mesh.origin_z_ = input.bounds_min.z;
    mesh.walkable_.assign(total, input.rasterize_terrain ? 0u : 1u);
    mesh.heights_.assign(total, input.default_ground_y);

    const float radius_cells = config.agent_radius / config.cell_size;
    const float min_y = input.bounds_min.y;
    const float max_y = input.bounds_max.y;

    if (input.rasterize_terrain && input.vertices.size() >= 3 && input.indices.size() >= 3) {
        const float cos_slope = std::cos(config.max_slope_deg * 3.14159265358979323846f / 180.0f);
        std::vector<uint8_t> covered(total, 0);
        for (size_t i = 0; i + 2 < input.indices.size(); i += 3) {
            const uint32_t ia = input.indices[i], ib = input.indices[i + 1], ic = input.indices[i + 2];
            if (ia >= input.vertices.size() || ib >= input.vertices.size() || ic >= input.vertices.size()) continue;
            const Vec3 a = input.vertices[ia], b = input.vertices[ib], c = input.vertices[ic];
            const Vec3 n = Vec3::cross(b - a, c - a);
            const float len = std::sqrt(Vec3::dot(n, n));
            if (!(len > 1e-6f) || std::fabs(n.y) / len < cos_slope) continue;
            const int min_x = std::max(0, static_cast<int>(std::floor((std::min({a.x, b.x, c.x}) - mesh.origin_x_) / config.cell_size)));
            const int max_x = std::min(static_cast<int>(width) - 1,
                                       static_cast<int>(std::floor((std::max({a.x, b.x, c.x}) - mesh.origin_x_) / config.cell_size)));
            const int min_z = std::max(0, static_cast<int>(std::floor((std::min({a.z, b.z, c.z}) - mesh.origin_z_) / config.cell_size)));
            const int max_z = std::min(static_cast<int>(depth) - 1,
                                       static_cast<int>(std::floor((std::max({a.z, b.z, c.z}) - mesh.origin_z_) / config.cell_size)));
            for (int z = min_z; z <= max_z; ++z) {
                for (int x = min_x; x <= max_x; ++x) {
                    const float px = mesh.origin_x_ + (static_cast<float>(x) + 0.5f) * config.cell_size;
                    const float pz = mesh.origin_z_ + (static_cast<float>(z) + 0.5f) * config.cell_size;
                    float u = 0.0f, v = 0.0f;
                    if (!barycentric_2d(px, pz, a.x, a.z, b.x, b.z, c.x, c.z, u, v)) continue;
                    const size_t idx = mesh.index(static_cast<uint32_t>(x), static_cast<uint32_t>(z));
                    const float h = a.y + u * (b.y - a.y) + v * (c.y - a.y);
                    if (!covered[idx] || h > mesh.heights_[idx]) mesh.heights_[idx] = h;
                    covered[idx] = 1u;
                }
            }
        }
        mesh.walkable_ = std::move(covered);
    }

    for (const auto& obs : input.obstacles) {
        if (!obs.blocked) continue;
        if (obs.max.y < min_y - config.agent_height || obs.min.y > max_y + config.agent_height) continue;
        const int min_x = static_cast<int>(std::floor((obs.min.x - mesh.origin_x_) / config.cell_size - radius_cells));
        const int max_x = static_cast<int>(std::floor((obs.max.x - mesh.origin_x_) / config.cell_size + radius_cells));
        const int min_z = static_cast<int>(std::floor((obs.min.z - mesh.origin_z_) / config.cell_size - radius_cells));
        const int max_z = static_cast<int>(std::floor((obs.max.z - mesh.origin_z_) / config.cell_size + radius_cells));
        for (int z = std::max(0, min_z); z <= std::min(static_cast<int>(depth) - 1, max_z); ++z) {
            for (int x = std::max(0, min_x); x <= std::min(static_cast<int>(width) - 1, max_x); ++x) {
                mesh.walkable_[mesh.index(static_cast<uint32_t>(x), static_cast<uint32_t>(z))] = 0u;
            }
        }
    }

    mesh.walkable_count_ = 0;
    for (uint8_t w : mesh.walkable_) {
        if (w) ++mesh.walkable_count_;
    }
    if (mesh.walkable_count_ == 0) {
        return make_error(ErrorCode::InvalidArgument, "navmesh has no walkable cells");
    }
    return mesh;
}

} // namespace moonlite::navmesh
