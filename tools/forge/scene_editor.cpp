#include "scene_editor.hpp"

#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/gpak.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <unordered_map>

namespace moonlite::forge {

namespace {

// Deterministic Gear table for FastCDC rolling hash
constexpr std::array<uint64_t, 256> make_gear_table() noexcept {
    std::array<uint64_t, 256> tbl{};
    uint64_t s = 0x9E3779B97F4A7C15ULL;
    for (size_t i = 0; i < 256; ++i) {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        tbl[i] = s * 0x2545F4914F6CDD1DULL;
    }
    return tbl;
}

constexpr auto kGearTable = make_gear_table();

bool read_bytes_file(const std::filesystem::path& p, std::vector<std::byte>& out) noexcept {
    std::FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::rewind(f);
    if (sz < 0) {
        std::fclose(f);
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    const bool ok = (sz == 0) || std::fread(out.data(), 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz);
    std::fclose(f);
    return ok;
}

bool write_bytes_file(const std::filesystem::path& p, std::span<const std::byte> data) noexcept {
    std::FILE* f = std::fopen(p.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

std::string b64_encode(std::span<const std::byte> data) noexcept {
    static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t b0 = static_cast<uint8_t>(data[i]);
        const uint32_t b1 = (i + 1 < data.size()) ? static_cast<uint8_t>(data[i + 1]) : 0u;
        const uint32_t b2 = (i + 2 < data.size()) ? static_cast<uint8_t>(data[i + 2]) : 0u;
        const uint32_t t = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(t >> 18) & 0x3F]);
        out.push_back(kTbl[(t >> 12) & 0x3F]);
        out.push_back((i + 1 < data.size()) ? kTbl[(t >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < data.size()) ? kTbl[t & 0x3F] : '=');
    }
    return out;
}

} // namespace

std::vector<CdcChunkInfo> fastcdc_split(std::span<const std::byte> data,
                                        uint32_t min_sz,
                                        uint32_t avg_sz,
                                        uint32_t max_sz) noexcept {
    std::vector<CdcChunkInfo> chunks;
    if (data.empty()) return chunks;
    min_sz = std::max<uint32_t>(256, min_sz);
    avg_sz = std::max(min_sz, avg_sz);
    max_sz = std::max(avg_sz, max_sz);

    const uint64_t mask_s = (uint64_t(avg_sz) * 2ULL) - 1ULL;
    const uint64_t mask_l = std::max<uint64_t>(1ULL, (uint64_t(avg_sz) / 2ULL) - 1ULL);

    size_t offset = 0;
    while (offset < data.size()) {
        const size_t rem = data.size() - offset;
        if (rem <= min_sz) {
            const auto sl = data.subspan(offset, rem);
            chunks.push_back(CdcChunkInfo{offset, rem, blake3_256(sl)});
            break;
        }
        const size_t normal_end = std::min(rem, size_t(avg_sz));
        const size_t max_end = std::min(rem, size_t(max_sz));
        size_t cut = max_end;
        uint64_t fp = 0;

        size_t i = min_sz;
        for (; i < normal_end; ++i) {
            fp = (fp << 1) + kGearTable[static_cast<uint8_t>(data[offset + i])];
            if ((fp & mask_s) == 0) {
                cut = i + 1;
                break;
            }
        }
        if (cut == max_end && i < max_end) {
            for (; i < max_end; ++i) {
                fp = (fp << 1) + kGearTable[static_cast<uint8_t>(data[offset + i])];
                if ((fp & mask_l) == 0) {
                    cut = i + 1;
                    break;
                }
            }
        }
        const auto sl = data.subspan(offset, cut);
        chunks.push_back(CdcChunkInfo{offset, cut, blake3_256(sl)});
        offset += cut;
    }
    return chunks;
}

Result<PublishBundleResult> publish_gpak_bundle(std::string_view project_dir,
                                                std::string_view out_dir,
                                                std::string_view entry_module) noexcept {
    const std::filesystem::path in_root(project_dir);
    const std::filesystem::path out_root(out_dir);
    std::error_code ec;
    if (!std::filesystem::exists(in_root, ec)) {
        return make_error(ErrorCode::NotFound, "publish input directory missing");
    }
    std::filesystem::create_directories(out_root / "chunks", ec);

    GpakBuildInput input;
    input.manifest.engine_major = 0;
    input.manifest.engine_minor = 1;
    input.manifest.api_version = 1;
    input.manifest.bytecode_version = 6;
    input.manifest.entry_module = std::string(entry_module);
    input.manifest.title = in_root.filename().empty() ? "MoonLite Game" : in_root.filename().string();
    input.enable_zstd = true;

    for (const auto& entry : std::filesystem::recursive_directory_iterator(in_root, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::vector<std::byte> bytes;
        if (!read_bytes_file(entry.path(), bytes)) continue;
        std::string vpath = std::filesystem::relative(entry.path(), in_root, ec).generic_string();
        ChunkPriority prio = ChunkPriority::Essential;
        if (entry.path().extension() == ".luau") {
            auto bc = script::LuauVm::compile_source(
                std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), 2);
            if (!bc) return std::unexpected(bc.error());
            bytes = std::move(*bc);
            vpath += "c";
            prio = ChunkPriority::Bytecode;
        } else if (entry.path().extension() == ".ktx2" || entry.path().extension() == ".mesh") {
            prio = ChunkPriority::Streaming;
        }
        input.chunks.push_back(GpakInputChunk{std::move(vpath), prio, std::move(bytes)});
    }

    auto packed = GpakPackage::pack(input);
    if (!packed) return std::unexpected(packed.error());

    const auto gpak_path = out_root / "game.gpak";
    if (!write_bytes_file(gpak_path, *packed)) {
        return make_error(ErrorCode::IoError, "failed to write published .gpak");
    }

    const Hash256 gpak_hash = blake3_256(*packed);
    const std::string sri = "blake3-" + b64_encode(std::as_bytes(std::span{gpak_hash}));
    const auto cdc = fastcdc_split(*packed);

    for (const auto& c : cdc) {
        const std::string cname = hash_to_hex(c.blake3) + ".cdc";
        (void)write_bytes_file(out_root / "chunks" / cname,
                               std::span<const std::byte>(packed->data() + c.offset, c.size));
    }

    std::string manifest_json = "{\n";
    manifest_json += "  \"title\": \"" + input.manifest.title + "\",\n";
    manifest_json += "  \"engine\": \"0.1\",\n";
    manifest_json += "  \"entry_module\": \"" + input.manifest.entry_module + "\",\n";
    manifest_json += "  \"gpak\": \"game.gpak\",\n";
    manifest_json += "  \"size\": " + std::to_string(packed->size()) + ",\n";
    manifest_json += "  \"integrity\": \"" + sri + "\",\n";
    manifest_json += "  \"fastcdc_chunks\": [\n";
    for (size_t i = 0; i < cdc.size(); ++i) {
        manifest_json += "    {\"offset\": " + std::to_string(cdc[i].offset) +
                         ", \"size\": " + std::to_string(cdc[i].size) +
                         ", \"blake3\": \"" + hash_to_hex(cdc[i].blake3) + "\"}";
        manifest_json += (i + 1 < cdc.size()) ? ",\n" : "\n";
    }
    manifest_json += "  ]\n}\n";

    const auto man_path = out_root / "publish_manifest.json";
    if (!write_bytes_file(man_path, std::as_bytes(std::span{manifest_json.data(), manifest_json.size()}))) {
        return make_error(ErrorCode::IoError, "failed to write publish_manifest.json");
    }

    return PublishBundleResult{
        gpak_path.string(),
        man_path.string(),
        static_cast<uint32_t>(input.chunks.size()),
        static_cast<uint32_t>(cdc.size()),
        packed->size(),
        gpak_hash,
    };
}

SceneAsset SceneDocument::to_scene_asset() const noexcept {
    SceneAsset asset;
    asset.name = name;
    asset.entities = entities;
    return asset;
}

SceneDocument SceneDocument::from_scene_asset(const SceneAsset& asset) noexcept {
    SceneDocument doc;
    doc.name = asset.name;
    doc.entities = asset.entities;
    return doc;
}

SceneDocument SceneDocument::capture_from_world(EcsWorld& world, std::string scene_name) noexcept {
    SceneDocument doc;
    doc.name = std::move(scene_name);

    std::vector<EntityId> ids;
    world.each<Transform>([&](EntityId id, Transform&) { ids.push_back(id); });
    std::unordered_map<uint32_t, int32_t> index_of;
    index_of.reserve(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        index_of[static_cast<uint32_t>(ids[i].to_bits())] = static_cast<int32_t>(i);
    }

    doc.entities.reserve(ids.size());
    for (EntityId id : ids) {
        SceneEntityTemplate t;
        t.name = "Entity_" + std::to_string(id.index);
        if (const auto* tr = world.try_get<Transform>(id)) t.transform = *tr;
        if (const auto* mr = world.try_get<MeshRenderer>(id)) {
            t.has_mesh = true;
            t.mesh = *mr;
        }
        if (const auto* rm = world.try_get<RenderMaterial>(id)) {
            t.has_material = true;
            t.material = *rm;
        }
        if (const auto* vel = world.try_get<Velocity>(id)) {
            t.has_velocity = true;
            t.velocity = *vel;
        }
        if (const auto* light = world.try_get<LightComponent>(id)) {
            t.has_light = true;
            t.light.color = light->color;
            t.light.intensity = light->intensity;
            t.light.radius = light->radius;
            t.light.enabled = (light->flags & 1u) != 0 ? 1 : 0;
        }
        if (const auto* animator = world.try_get<AnimatorComponent>(id)) {
            t.has_animator = true;
            t.animator.animator_id = animator->animator_id;
            t.animator.speed = animator->speed;
        }
        if (const auto* script = world.try_get<ScriptComponent>(id)) {
            t.has_script = true;
            t.script.module = script->module;
        }
        if (const auto* parent = world.try_get<Parent>(id)) {
            const auto it = index_of.find(static_cast<uint32_t>(parent->entity.to_bits()));
            if (it != index_of.end()) t.parent_index = it->second;
        }
        doc.entities.push_back(std::move(t));
    }
    return doc;
}

void SceneDocument::restore_to_world(EcsWorld& world) const noexcept {
    std::vector<EntityId> alive_ids;
    world.each<Transform>([&](EntityId id, Transform&) { alive_ids.push_back(id); });
    for (EntityId id : alive_ids) {
        world.destroy(id);
    }

    std::vector<EntityId> spawned;
    spawned.reserve(entities.size());
    for (const auto& ed : entities) {
        const EntityId id = world.spawn();
        if (id.is_null()) break;
        Transform tr = ed.transform;
        tr.dirty = 1;
        (void)world.add_component<Transform>(id, tr);
        (void)world.add_component<WorldTransform>(id, WorldTransform{});
        if (ed.has_mesh) (void)world.add_component<MeshRenderer>(id, ed.mesh);
        if (ed.has_material) (void)world.add_component<RenderMaterial>(id, ed.material);
        if (ed.has_velocity) (void)world.add_component<Velocity>(id, ed.velocity);
        if (ed.has_light) {
            (void)world.add_component<LightComponent>(id, LightComponent{
                ed.light.color, ed.light.intensity, ed.light.radius, ed.light.enabled ? 1u : 0u});
        }
        if (ed.has_animator) {
            (void)world.add_component<AnimatorComponent>(id, AnimatorComponent{
                ed.animator.animator_id, ed.animator.speed, 1u});
        }
        if (ed.has_script) {
            ScriptComponent sc{};
            const size_t n = std::min(ed.script.module.size(), sizeof(sc.module) - 1);
            std::memcpy(sc.module, ed.script.module.data(), n);
            sc.module[n] = '\0';
            (void)world.add_component<ScriptComponent>(id, sc);
        }
        spawned.push_back(id);
    }

    for (size_t i = 0; i < spawned.size() && i < entities.size(); ++i) {
        const int32_t pidx = entities[i].parent_index;
        if (pidx >= 0 && static_cast<size_t>(pidx) < spawned.size()) {
            (void)world.add_component<Parent>(spawned[i], Parent{spawned[static_cast<size_t>(pidx)], 1, 0});
        }
    }
    world.flush_commands();
}

Result<std::vector<std::byte>> SceneDocument::serialize() const noexcept {
    return to_scene_asset().serialize_binary();
}

Result<SceneDocument> SceneDocument::deserialize(std::span<const std::byte> data) noexcept {
    auto asset = SceneAsset::deserialize_binary(data);
    if (!asset) return std::unexpected(asset.error());
    return from_scene_asset(*asset);
}

bool PlayModeSession::enter_play(EcsWorld& world) noexcept {
    if (playing_) return false;
    pre_play_snapshot_ = SceneDocument::capture_from_world(world, "PrePlaySnapshot");
    playing_ = true;
    return true;
}

bool PlayModeSession::exit_play_rollback(EcsWorld& world) noexcept {
    if (!playing_) return false;
    pre_play_snapshot_.restore_to_world(world);
    playing_ = false;
    return true;
}

void UndoHistory::push_and_execute(std::unique_ptr<UndoCommand> cmd) noexcept {
    if (!cmd) return;
    if (cursor_ < stack_.size()) {
        stack_.erase(stack_.begin() + static_cast<ptrdiff_t>(cursor_), stack_.end());
    }
    cmd->execute();
    stack_.push_back(std::move(cmd));
    cursor_ = stack_.size();
}

bool UndoHistory::undo() noexcept {
    if (!can_undo()) return false;
    --cursor_;
    stack_[cursor_]->undo();
    return true;
}

bool UndoHistory::redo() noexcept {
    if (!can_redo()) return false;
    stack_[cursor_]->execute();
    ++cursor_;
    return true;
}

} // namespace moonlite::forge
