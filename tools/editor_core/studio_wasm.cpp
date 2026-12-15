#include "moonlite/editor/command_service.hpp"
#include "moonlite/editor/reflection_export.hpp"
#include "moonlite/editor/studio_runtime.hpp"
#include "moonlite/ecs/reflection.hpp"
#include "moonlite/platform/worker_platform_host.hpp"

#include <emscripten/emscripten.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

// Declare host before runtime so runtime (which holds a host callback pointer) is destroyed first.
std::unique_ptr<moonlite::platform::WorkerPlatformHost> g_host;
std::unique_ptr<moonlite::editor::StudioRuntime> g_runtime;
moonlite::editor::StudioSnapshot g_snapshot_cache;
bool g_snapshot_valid = false;
std::string g_last_error;

void append_json_string(std::string& out, std::string_view text) noexcept {
	out.push_back('"');
	for (const char c : text) {
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (static_cast<unsigned char>(c) < 0x20) {
					char buf[8];
					std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
					out += buf;
				} else {
					out.push_back(c);
				}
		}
	}
	out.push_back('"');
}

void append_json_float(std::string& out, float value) noexcept {
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(value));
	out += buf;
}

const char* inspector_type_name(moonlite::ecs::FieldType type) noexcept {
	using moonlite::ecs::FieldType;
	switch (type) {
		case FieldType::Bool: return "Bool";
		case FieldType::Int32: return "Int32";
		case FieldType::UInt32: return "UInt32";
		case FieldType::Float: return "Float";
		case FieldType::Vec3: return "Vec3";
		case FieldType::Quat: return "Quat";
		case FieldType::Color3: return "Color3";
		case FieldType::Color4: return "Color4";
		case FieldType::Enum: return "Enum";
		case FieldType::StringFixed: return "StringFixed";
		case FieldType::AssetRef: return "AssetRef";
		case FieldType::EntityId: return "EntityId";
		case FieldType::Unknown: break;
	}
	return "Unknown";
}

void append_field_value(std::string& out, const moonlite::ecs::FieldDesc& field,
                        const std::byte* ptr) noexcept {
	using moonlite::ecs::FieldType;
	switch (field.type) {
		case FieldType::Bool: {
			uint8_t value = 0;
			std::memcpy(&value, ptr, sizeof(value));
			out += value ? "true" : "false";
			break;
		}
		case FieldType::Int32:
		case FieldType::Enum:
		case FieldType::EntityId: {
			int32_t value = 0;
			std::memcpy(&value, ptr, std::min(sizeof(value), static_cast<size_t>(field.size)));
			out += std::to_string(value);
			break;
		}
		case FieldType::UInt32: {
			uint32_t value = 0;
			std::memcpy(&value, ptr, std::min(sizeof(value), static_cast<size_t>(field.size)));
			out += std::to_string(value);
			break;
		}
		case FieldType::Float: {
			float value = 0.0f;
			std::memcpy(&value, ptr, sizeof(value));
			append_json_float(out, value);
			break;
		}
		case FieldType::Vec3:
		case FieldType::Color3: {
			moonlite::Vec3 value{};
			std::memcpy(&value, ptr, sizeof(value));
			out.push_back('[');
			append_json_float(out, value.x);
			out.push_back(',');
			append_json_float(out, value.y);
			out.push_back(',');
			append_json_float(out, value.z);
			out.push_back(']');
			break;
		}
		case FieldType::Quat: {
			moonlite::Quat value{};
			std::memcpy(&value, ptr, sizeof(value));
			out.push_back('[');
			append_json_float(out, value.x);
			out.push_back(',');
			append_json_float(out, value.y);
			out.push_back(',');
			append_json_float(out, value.z);
			out.push_back(',');
			append_json_float(out, value.w);
			out.push_back(']');
			break;
		}
		case FieldType::Color4: {
			float value[4]{};
			std::memcpy(value, ptr, sizeof(value));
			out.push_back('[');
			for (int i = 0; i < 4; ++i) {
				if (i > 0) out.push_back(',');
				append_json_float(out, value[i]);
			}
			out.push_back(']');
			break;
		}
		case FieldType::StringFixed: {
			const char* chars = reinterpret_cast<const char*>(ptr);
			size_t length = 0;
			while (length < field.size && chars[length] != '\0') ++length;
			append_json_string(out, std::string_view(chars, length));
			break;
		}
		case FieldType::AssetRef:
		case FieldType::Unknown:
			out += "null";
			break;
	}
}

std::string build_inspector_json() noexcept {
	std::string out = "{\"entity\":null,\"components\":[]}";
	if (!g_runtime || !g_runtime->editor().selected_valid()) {
		return out;
	}
	const auto id = g_runtime->editor().selected();
	if (id.is_null()) {
		return out;
	}

	out = "{\"entity\":{\"index\":" + std::to_string(id.index) +
	      ",\"generation\":" + std::to_string(id.gen) + ",\"name\":";
	append_json_string(out, g_runtime->editor().entity_name(id));
	out += "},\"components\":[";

	bool first_component = true;
	for (const auto& schema : moonlite::ecs::all_component_schemas()) {
		const std::byte* raw = g_runtime->world().try_get_raw(id, schema.id);
		if (!raw) continue;
		if (!first_component) out.push_back(',');
		first_component = false;
		out += "{\"name\":";
		append_json_string(out, schema.name);
		out += ",\"fields\":[";

		bool first_field = true;
		for (size_t i = 0; i < schema.field_count; ++i) {
			const auto& field = schema.fields[i];
			if ((field.flags & moonlite::ecs::kFieldFlagHidden) != 0u) continue;
			if (!first_field) out.push_back(',');
			first_field = false;
			out += "{\"name\":";
			append_json_string(out, field.name ? field.name : "");
			out += ",\"label\":";
			append_json_string(out, field.label ? field.label : (field.name ? field.name : ""));
			out += ",\"type\":";
			append_json_string(out, inspector_type_name(field.type));
			out += ",\"value\":";
			append_field_value(out, field, raw + field.offset);
			out += ",\"readOnly\":";
			out += ((field.flags & moonlite::ecs::kFieldFlagReadOnly) != 0u) ? "true" : "false";
			out += ",\"min\":";
			append_json_float(out, field.min_value);
			out += ",\"max\":";
			append_json_float(out, field.max_value);
			out += ",\"step\":";
			append_json_float(out, field.step);
			out.push_back('}');
		}
		out += "]}";
	}
	out += "]}";
	return out;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE uint32_t ml_studio_wasm_api_version() noexcept {
    return 1;
}

EMSCRIPTEN_KEEPALIVE const char* ml_studio_wasm_adapter_name() noexcept {
    if (!g_runtime) return "Uninitialized";
    const auto& name = g_runtime->adapter_name();
    return name.empty() ? "Uninitialized" : name.c_str();
}

EMSCRIPTEN_KEEPALIVE void ml_studio_wasm_bind_canvas() noexcept {
    EM_ASM({
        if (typeof GL !== 'undefined' && GL.offscreenCanvases && Module.canvas) {
            GL.offscreenCanvases['canvas'] = Module.canvas;
        }
    });
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_init(uint32_t width, uint32_t height) noexcept {
    g_runtime.reset();
    g_host.reset();

    const uint32_t w = width ? width : 1280u;
    const uint32_t h = height ? height : 720u;

    moonlite::platform::ViewportConfig vp{};
    vp.width = w;
    vp.height = h;
    vp.title = "MoonLite Studio";
    g_host = std::make_unique<moonlite::platform::WorkerPlatformHost>(vp);

    moonlite::editor::StudioRuntimeConfig cfg{};
    cfg.width = w;
    cfg.height = h;
    g_runtime = std::make_unique<moonlite::editor::StudioRuntime>(cfg);
    if (auto init = g_runtime->initialize(*g_host); !init) {
        g_runtime.reset();
        g_host.reset();
        return 0;
    }
    return 1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_tick() noexcept {
    if (!g_runtime) return 0;
    return g_runtime->tick(1.0 / 60.0);
}

EMSCRIPTEN_KEEPALIVE uint64_t ml_studio_wasm_frame_count() noexcept {
    return g_runtime ? g_runtime->frame_count() : 0;
}

EMSCRIPTEN_KEEPALIVE void ml_studio_wasm_resize(uint32_t width, uint32_t height) noexcept {
    if (!g_runtime || width == 0 || height == 0) return;
    g_runtime->resize(width, height);
}

EMSCRIPTEN_KEEPALIVE void ml_studio_wasm_shutdown() noexcept {
    // Destroy runtime before host: runtime holds a host callback pointer and owns GPU state.
    g_runtime.reset();
    g_host.reset();
    g_snapshot_valid = false;
    g_last_error.clear();
}

// ---- Editor core command / scene / input bridge (Phase 0 subset) ----

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_push_input(const float* axes, uint32_t button_mask,
                                                   float wheel) noexcept {
    if (!g_host || !axes) return -1;
    moonlite::platform::InputSnapshot in{};
    in.move_x = axes[0];
    in.move_y = axes[1];
    in.look_dx = axes[2];
    in.look_dy = axes[3];
    in.buttons_mask = button_mask;
    // Wheel speed is additive in input.look_dy? Keep separated until camera speed command exists.
    (void)wheel;
    g_host->push_input(in);
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_scene_open(const uint8_t* data, uint32_t len) noexcept {
    if (!g_runtime || (!data && len > 0)) return -1;
    std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), len);
    return g_runtime->open_scene(bytes) ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_scene_save(uint8_t* out, uint32_t cap,
                                                   uint32_t* out_len) noexcept {
    if (!g_runtime) return -1;
    auto saved = g_runtime->save_scene();
    if (!saved) return -1;
    if (out_len) *out_len = static_cast<uint32_t>(saved->size());
    if (!out || cap < saved->size()) return -2;
    std::memcpy(out, saved->data(), saved->size());
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_vfs_put(const char* path, const uint8_t* data,
                                                uint32_t len) noexcept {
    if (!g_runtime || !path) return -1;
    std::vector<std::byte> bytes;
    if (data && len > 0) {
        bytes.resize(len);
        std::memcpy(bytes.data(), data, len);
    }
    g_runtime->vfs().put_overlay_file(path, std::move(bytes));
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_vfs_read(const char* path, uint8_t* out, uint32_t cap,
                                                 uint32_t* out_len) noexcept {
    if (!g_runtime || !path) return -1;
    auto file = g_runtime->vfs().read_file(path);
    if (!file) return -1;
    if (out_len) *out_len = static_cast<uint32_t>(file->size());
    if (!out || cap < file->size()) return -2;
    std::memcpy(out, file->data(), file->size());
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_vfs_next_request(uint8_t* out, uint32_t cap,
                                                         uint32_t* out_len) noexcept {
    if (!g_runtime) return -1;
    std::string path;
    if (!g_runtime->poll_vfs_request(path)) {
        if (out_len) *out_len = 0;
        return 0;
    }
    if (out_len) *out_len = static_cast<uint32_t>(path.size());
    if (!out || cap < path.size()) return -2;
    if (!path.empty()) std::memcpy(out, path.data(), path.size());
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_play_control(uint32_t op) noexcept {
    if (!g_runtime) return -1;
    return g_runtime->play_control(op) ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_pick_rect(uint32_t x, uint32_t y, uint32_t width,
                                                  uint32_t height, uint32_t* out_ids,
                                                  uint32_t capacity, uint32_t* out_count) noexcept {
    if (!g_runtime) return -1;
    auto ids = g_runtime->editor().select_in_rect(g_runtime->renderer(), g_runtime->rhi(),
                                                  x, y, width, height);
    if (out_count) *out_count = static_cast<uint32_t>(ids.size());
    if (ids.empty()) return 0;
    if (!out_ids || capacity < ids.size()) return -2;
    for (size_t i = 0; i < ids.size(); ++i) {
        out_ids[i] = static_cast<uint32_t>(ids[i].to_bits());
    }
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_dispatch_commands(const uint8_t* json, uint32_t len) noexcept {
    if (!g_runtime || (!json && len > 0)) return -1;
    const std::string_view text(reinterpret_cast<const char*>(json), len);
    const auto result = g_runtime->commands().dispatch_json(text);
    g_last_error = result.error;
    return result.ok ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE const char* ml_studio_wasm_last_error() noexcept {
    return g_last_error.c_str();
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_get_schema(uint8_t* out, uint32_t cap,
                                                   uint32_t* out_len) noexcept {
    static const std::string schema = moonlite::editor::export_reflection_schema_json();
    if (out_len) *out_len = static_cast<uint32_t>(schema.size());
    if (!out || cap < schema.size()) return -2;
    std::memcpy(out, schema.data(), schema.size());
    return 0;
}

EMSCRIPTEN_KEEPALIVE const char* ml_studio_wasm_schema_json() noexcept {
    static const std::string schema = moonlite::editor::export_reflection_schema_json();
    return schema.c_str();
}

EMSCRIPTEN_KEEPALIVE uint32_t ml_studio_wasm_schema_version() noexcept {
    return 1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_dispatch_commands_json(const char* json) noexcept {
    if (!g_runtime || !json) return -1;
    const auto result = g_runtime->commands().dispatch_json(json);
    g_last_error = result.error;
    return result.ok ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_push_input_axes(float move_x, float move_y,
                                                        float look_x, float look_y,
                                                        uint32_t button_mask) noexcept {
    if (!g_host) return -1;
    moonlite::platform::InputSnapshot in{};
    in.move_x = move_x;
    in.move_y = move_y;
    in.look_dx = look_x;
    in.look_dy = look_y;
    in.buttons_mask = button_mask;
    g_host->push_input(in);
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_build_snapshot() noexcept {
    if (!g_runtime) return -1;
    g_snapshot_cache = g_runtime->build_snapshot();
    g_snapshot_valid = true;
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_publish_snapshot(uint8_t* out, uint32_t capacity) noexcept {
    if (!g_runtime || !out) return -1;
    std::span<uint8_t> ring(out, capacity);
    return g_runtime->publish_snapshot(ring) ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE const char* ml_studio_wasm_snapshot_json_str(uint32_t kind) noexcept {
    if (!g_snapshot_valid) return "";
    switch (kind) {
        case 1: return g_snapshot_cache.entities_json.c_str();
        case 2: return g_snapshot_cache.selection_json.c_str();
        case 3: return g_snapshot_cache.profiler_json.c_str();
        default: return "";
    }
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_snapshot_json(uint32_t kind, uint8_t* out, uint32_t cap,
                                                      uint32_t* out_len) noexcept {
    if (!g_snapshot_valid) return -1;
    const std::string* text = nullptr;
    switch (kind) {
        case 1: text = &g_snapshot_cache.entities_json; break;
        case 2: text = &g_snapshot_cache.selection_json; break;
        case 3: text = &g_snapshot_cache.profiler_json; break;
        default: return -1;
    }
    if (out_len) *out_len = static_cast<uint32_t>(text->size());
    if (!out || cap < text->size()) return -2;
    std::memcpy(out, text->data(), text->size());
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_undo() noexcept {
    if (!g_runtime) return -1;
    return g_runtime->commands().undo() ? 0 : 1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_redo() noexcept {
    if (!g_runtime) return -1;
    return g_runtime->commands().redo() ? 0 : 1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_asset_bind(const char* guid, const char* vfs_path,
                                                   uint32_t type) noexcept {
    if (!g_runtime || !guid || !vfs_path) return -1;
    if (type > static_cast<uint32_t>(moonlite::AssetType::Material)) return -1;
    g_runtime->assets().bind(guid, vfs_path, static_cast<moonlite::AssetType>(type));
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_asset_unbind(const char* guid) noexcept {
    if (!g_runtime || !guid) return -1;
    g_runtime->assets().unbind(guid);
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_debug_request(const char* json, uint32_t len, char* out,
                                                      uint32_t cap) noexcept {
    if (!g_runtime) return -1;
    auto* debug = g_runtime->debug_session();
    if (!debug) return -1;
    if (!json && len > 0) return -1;
    const std::string_view request(json ? json : "", len);
    auto messages = debug->handle_request(request);
    std::string response = "[";
    for (size_t i = 0; i < messages.size(); ++i) {
        if (i > 0) response.push_back(',');
        response += messages[i];
    }
    response.push_back(']');
    if (!out || cap < response.size()) return -2;
    std::memcpy(out, response.data(), response.size());
    return static_cast<int>(response.size());
}

EMSCRIPTEN_KEEPALIVE uint32_t ml_studio_wasm_debug_poll_event(char* out, uint32_t cap) noexcept {
    if (!g_runtime) return 0xFFFFFFFFu;
    auto* debug = g_runtime->debug_session();
    if (!debug) return 0xFFFFFFFFu;
    std::string event;
    if (!debug->poll_event(event)) return 0u;
    if (!out || cap < event.size()) return 0xFFFFFFFEu;
    std::memcpy(out, event.data(), event.size());
    return static_cast<uint32_t>(event.size());
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_rpc_request(const char* json, uint32_t len, char* out,
                                                    uint32_t cap) noexcept {
    if (!g_runtime || (!json && len > 0)) return -1;
    moonlite::editor::EditorCommandService service(g_runtime->commands());
    const std::string response =
        service.handle_json_rpc(std::string_view(json ? json : "", len));
    if (response.empty()) return 0;
    if (!out || cap < response.size()) return -2;
    std::memcpy(out, response.data(), response.size());
    return static_cast<int>(response.size());
}

EMSCRIPTEN_KEEPALIVE const char* ml_studio_wasm_inspector_json() noexcept {
    static std::string json;
    json = build_inspector_json();
    return json.c_str();
}

} // extern "C"
