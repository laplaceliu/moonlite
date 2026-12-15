#include "scene_text.hpp"

#include <cstdlib>
#include <string>
#include <vector>

namespace moonlite::forge {

namespace {

std::vector<std::string_view> tokenize(std::string_view line) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        if (i >= line.size() || line[i] == '#') break;
        const size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '\r' && line[i] != '#') ++i;
        out.push_back(line.substr(start, i - start));
    }
    return out;
}

bool to_f32(std::string_view tok, float& out) noexcept {
    if (tok.empty()) return false;
    char buf[64];
    if (tok.size() >= sizeof(buf)) return false;
    for (size_t i = 0; i < tok.size(); ++i) buf[i] = tok[i];
    buf[tok.size()] = '\0';
    char* end = nullptr;
    const float v = std::strtof(buf, &end);
    if (end == buf || *end != '\0') return false;
    out = v;
    return true;
}

bool to_u32(std::string_view tok, uint32_t& out) noexcept {
    if (tok.empty()) return false;
    char buf[64];
    if (tok.size() >= sizeof(buf)) return false;
    for (size_t i = 0; i < tok.size(); ++i) buf[i] = tok[i];
    buf[tok.size()] = '\0';
    char* end = nullptr;
    const unsigned long v = std::strtoul(buf, &end, 10);
    if (end == buf || *end != '\0') return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool to_i32(std::string_view tok, int32_t& out) noexcept {
    if (tok.empty()) return false;
    char buf[64];
    if (tok.size() >= sizeof(buf)) return false;
    for (size_t i = 0; i < tok.size(); ++i) buf[i] = tok[i];
    buf[tok.size()] = '\0';
    char* end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    if (end == buf || *end != '\0') return false;
    out = static_cast<int32_t>(v);
    return true;
}

// Reads exactly `count` floats starting at token `first`.
bool read_floats(const std::vector<std::string_view>& toks, size_t first, size_t count, float* out) noexcept {
    if (toks.size() < first + count) return false;
    for (size_t i = 0; i < count; ++i) {
        if (!to_f32(toks[first + i], out[i])) return false;
    }
    return true;
}

Error line_error(size_t line_no, std::string_view what) {
    return make_error(ErrorCode::InvalidFormat,
                      "scene text line " + std::to_string(line_no) + ": " + std::string(what))
        .error();
}

} // namespace

Result<SceneAsset> parse_scene_text(std::string_view text) noexcept {
    SceneAsset scene;
    bool in_entity = false;
    SceneEntityTemplate cur{};

    size_t pos = 0;
    size_t line_no = 0;
    while (pos <= text.size()) {
        const size_t nl = text.find('\n', pos);
        const std::string_view line = text.substr(pos, (nl == std::string_view::npos ? text.size() : nl) - pos);
        pos = (nl == std::string_view::npos) ? text.size() + 1 : nl + 1;
        ++line_no;

        const auto toks = tokenize(line);
        if (toks.empty()) continue;
        const std::string_view key = toks[0];

        if (!in_entity) {
            if (key == "scene") {
                if (toks.size() < 2) return std::unexpected(line_error(line_no, "scene needs a name"));
                scene.name = std::string(toks[1]);
                continue;
            }
            if (key == "entity") {
                if (toks.size() < 2) return std::unexpected(line_error(line_no, "entity needs a name"));
                cur = SceneEntityTemplate{};
                cur.name = std::string(toks[1]);
                in_entity = true;
                continue;
            }
            return std::unexpected(line_error(line_no, "expected 'scene' or 'entity'"));
        }

        if (key == "end") {
            scene.entities.push_back(std::move(cur));
            cur = SceneEntityTemplate{};
            in_entity = false;
            continue;
        }

        if (key == "pos") {
            float v[3]{};
            if (!read_floats(toks, 1, 3, v)) return std::unexpected(line_error(line_no, "pos expects 3 floats"));
            cur.transform.position = {v[0], v[1], v[2]};
        } else if (key == "rot") {
            float v[4]{};
            if (!read_floats(toks, 1, 4, v)) return std::unexpected(line_error(line_no, "rot expects 4 floats"));
            cur.transform.rotation = Quat{v[0], v[1], v[2], v[3]}.normalized();
        } else if (key == "scale") {
            float v[3]{};
            if (!read_floats(toks, 1, 3, v)) return std::unexpected(line_error(line_no, "scale expects 3 floats"));
            cur.transform.scale = {v[0], v[1], v[2]};
        } else if (key == "parent") {
            int32_t idx = -1;
            if (toks.size() < 2 || !to_i32(toks[1], idx)) {
                return std::unexpected(line_error(line_no, "parent expects an index"));
            }
            cur.parent_index = idx;
        } else if (key == "mesh") {
            uint32_t mesh_id = 0, mat_id = 0, flags = 1;
            if (toks.size() < 3 || !to_u32(toks[1], mesh_id) || !to_u32(toks[2], mat_id)) {
                return std::unexpected(line_error(line_no, "mesh expects mesh_id material_id [flags]"));
            }
            if (toks.size() >= 4 && !to_u32(toks[3], flags)) {
                return std::unexpected(line_error(line_no, "mesh flags must be an integer"));
            }
            cur.has_mesh = true;
            cur.mesh = MeshRenderer{mesh_id, mat_id, flags};
        } else if (key == "material") {
            float v[9]{};
            if (!read_floats(toks, 1, 8, v)) {
                return std::unexpected(line_error(line_no, "material expects r g b roughness metallic er eg eb [alpha]"));
            }
            cur.has_material = true;
            cur.material.base_color = {v[0], v[1], v[2]};
            cur.material.roughness = v[3];
            cur.material.metallic = v[4];
            cur.material.emissive = {v[5], v[6], v[7]};
            cur.material.alpha = (toks.size() >= 10 && to_f32(toks[9], v[8])) ? v[8] : 1.0f;
        } else if (key == "velocity") {
            float v[3]{};
            if (!read_floats(toks, 1, 3, v)) return std::unexpected(line_error(line_no, "velocity expects 3 floats"));
            cur.has_velocity = true;
            cur.velocity.linear = {v[0], v[1], v[2]};
        } else if (key == "physics") {
            uint32_t shape = 1, motion = 0, sensor = 0;
            float v[5]{};
            if (toks.size() < 8 || !to_u32(toks[1], shape) || !to_u32(toks[2], motion) ||
                !read_floats(toks, 3, 5, v)) {
                return std::unexpected(line_error(line_no, "physics expects shape motion hx hy hz mass restitution [is_sensor]"));
            }
            if (toks.size() >= 9 && !to_u32(toks[8], sensor)) {
                return std::unexpected(line_error(line_no, "physics is_sensor must be 0 or 1"));
            }
            cur.has_physics_body = true;
            cur.physics_body.shape = static_cast<uint8_t>(shape);
            cur.physics_body.motion = static_cast<uint8_t>(motion);
            cur.physics_body.is_sensor = static_cast<uint8_t>(sensor ? 1 : 0);
            cur.physics_body.half_extents = {v[0], v[1], v[2]};
            cur.physics_body.mass = v[3];
            cur.physics_body.restitution = v[4];
        } else if (key == "light") {
            float v[5]{};
            uint32_t enabled = 1;
            if (!read_floats(toks, 1, 5, v)) {
                return std::unexpected(line_error(line_no, "light expects r g b intensity radius [enabled]"));
            }
            if (toks.size() >= 7 && !to_u32(toks[6], enabled)) {
                return std::unexpected(line_error(line_no, "light enabled must be 0 or 1"));
            }
            cur.has_light = true;
            cur.light.color = {v[0], v[1], v[2]};
            cur.light.intensity = v[3];
            cur.light.radius = v[4];
            cur.light.enabled = static_cast<uint8_t>(enabled ? 1 : 0);
        } else if (key == "audio") {
            float v[4]{};
            uint32_t loop = 0;
            if (!read_floats(toks, 1, 4, v)) {
                return std::unexpected(line_error(line_no, "audio expects gain freq_hz min_dist max_dist [loop]"));
            }
            if (toks.size() >= 6 && !to_u32(toks[5], loop)) {
                return std::unexpected(line_error(line_no, "audio loop must be 0 or 1"));
            }
            cur.has_audio_emitter = true;
            cur.audio_emitter.gain = v[0];
            cur.audio_emitter.frequency_hz = v[1];
            cur.audio_emitter.min_distance = v[2];
            cur.audio_emitter.max_distance = v[3];
            cur.audio_emitter.loop = static_cast<uint8_t>(loop ? 1 : 0);
        } else if (key == "animator") {
            uint32_t id = 0;
            float speed = 1.0f;
            if (toks.size() < 4 || !to_u32(toks[1], id) || !to_f32(toks[2], speed)) {
                return std::unexpected(line_error(line_no, "animator expects animator_id speed initial_state"));
            }
            cur.has_animator = true;
            cur.animator.animator_id = id;
            cur.animator.speed = speed;
            cur.animator.initial_state = std::string(toks[3]);
        } else if (key == "script") {
            if (toks.size() < 2) return std::unexpected(line_error(line_no, "script expects a module name"));
            cur.has_script = true;
            cur.script.module = std::string(toks[1]);
        } else if (key == "mat") {
            if (toks.size() < 2) return std::unexpected(line_error(line_no, "mat expects a material name"));
            cur.material_name = std::string(toks[1]);
        } else {
            return std::unexpected(line_error(line_no, "unknown key '" + std::string(key) + "'"));
        }
    }

    if (in_entity) return std::unexpected(line_error(line_no, "unterminated entity block (missing 'end')"));
    if (scene.name.empty()) scene.name = "Scene";
    return scene;
}

} // namespace moonlite::forge
