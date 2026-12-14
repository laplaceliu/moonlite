#include "scene_editor.hpp"

#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/gpak.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>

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

template <typename T>
void append_pod(std::vector<std::byte>& out, const T& val) noexcept {
    const auto* b = reinterpret_cast<const std::byte*>(&val);
    out.insert(out.end(), b, b + sizeof(T));
}

void append_str(std::vector<std::byte>& out, std::string_view s) noexcept {
    const uint32_t len = static_cast<uint32_t>(s.size());
    append_pod(out, len);
    const auto* b = reinterpret_cast<const std::byte*>(s.data());
    out.insert(out.end(), b, b + len);
}

template <typename T>
bool read_pod(std::span<const std::byte> data, size_t& pos, T& out) noexcept {
    if (sizeof(T) > data.size() - pos) return false;
    std::memcpy(&out, data.data() + pos, sizeof(T));
    pos += sizeof(T);
    return true;
}

bool read_str(std::span<const std::byte> data, size_t& pos, std::string& out) noexcept {
    uint32_t len = 0;
    if (!read_pod(data, pos, len) || len > data.size() - pos) return false;
    out.assign(reinterpret_cast<const char*>(data.data() + pos), len);
    pos += len;
    return true;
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

SceneDocument SceneDocument::capture_from_world(EcsWorld& world, std::string scene_name) noexcept {
    SceneDocument doc;
    doc.name = std::move(scene_name);
    world.each<Transform>([&](EntityId id, Transform& t) {
        SceneEntityDesc desc;
        desc.name = "Entity_" + std::to_string(id.index);
        desc.transform = t;
        if (const auto* mr = world.try_get<MeshRenderer>(id)) {
            desc.has_mesh = true;
            desc.mesh_id = mr->mesh_id;
            desc.material_id = mr->material_id;
        }
        if (const auto* vel = world.try_get<Velocity>(id)) {
            desc.has_velocity = true;
            desc.velocity = vel->linear;
        }
        doc.entities.push_back(std::move(desc));
    });
    return doc;
}

void SceneDocument::restore_to_world(EcsWorld& world) const noexcept {
    std::vector<EntityId> alive_ids;
    world.each<Transform>([&](EntityId id, Transform&) { alive_ids.push_back(id); });
    for (EntityId id : alive_ids) {
        world.destroy(id);
    }
    for (const auto& ed : entities) {
        const EntityId id = world.spawn();
        if (id.is_null()) break;
        (void)world.add_component<Transform>(id, ed.transform);
        (void)world.add_component<WorldTransform>(id, WorldTransform{});
        if (ed.has_mesh) {
            (void)world.add_component<MeshRenderer>(id, MeshRenderer{ed.mesh_id, ed.material_id, 1u});
        }
        if (ed.has_velocity) {
            (void)world.add_component<Velocity>(id, Velocity{ed.velocity, {}});
        }
    }
}

Result<std::vector<std::byte>> SceneDocument::serialize() const noexcept {
    std::vector<std::byte> out;
    append_pod(out, kMagic);
    append_pod(out, uint32_t{1});
    append_str(out, name);
    append_pod(out, static_cast<uint32_t>(entities.size()));
    for (const auto& e : entities) {
        append_str(out, e.name);
        append_pod(out, e.transform);
        append_pod(out, static_cast<uint8_t>(e.has_mesh ? 1 : 0));
        append_pod(out, e.mesh_id);
        append_pod(out, e.material_id);
        append_pod(out, static_cast<uint8_t>(e.has_velocity ? 1 : 0));
        append_pod(out, e.velocity);
    }
    return out;
}

Result<SceneDocument> SceneDocument::deserialize(std::span<const std::byte> data) noexcept {
    size_t pos = 0;
    uint32_t magic = 0, ver = 0, count = 0;
    SceneDocument doc;
    if (!read_pod(data, pos, magic) || magic != kMagic ||
        !read_pod(data, pos, ver) || ver != 1 ||
        !read_str(data, pos, doc.name) ||
        !read_pod(data, pos, count)) {
        return make_error(ErrorCode::InvalidFormat, "invalid scene header");
    }
    doc.entities.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        SceneEntityDesc e;
        uint8_t hm = 0, hv = 0;
        if (!read_str(data, pos, e.name) ||
            !read_pod(data, pos, e.transform) ||
            !read_pod(data, pos, hm) ||
            !read_pod(data, pos, e.mesh_id) ||
            !read_pod(data, pos, e.material_id) ||
            !read_pod(data, pos, hv) ||
            !read_pod(data, pos, e.velocity)) {
            return make_error(ErrorCode::OutOfBounds, "scene entity truncated");
        }
        e.has_mesh = (hm != 0);
        e.has_velocity = (hv != 0);
        doc.entities.push_back(std::move(e));
    }
    return doc;
}

Result<std::vector<std::byte>> MaterialAssetDoc::serialize() const noexcept {
    std::vector<std::byte> out;
    append_pod(out, kMagic);
    append_pod(out, uint32_t{1});
    append_str(out, name);
    append_pod(out, base_color);
    append_pod(out, roughness);
    append_pod(out, metallic);
    append_pod(out, ao);
    append_str(out, albedo_ktx2_path);
    return out;
}

Result<MaterialAssetDoc> MaterialAssetDoc::deserialize(std::span<const std::byte> data) noexcept {
    size_t pos = 0;
    uint32_t magic = 0, ver = 0;
    MaterialAssetDoc mat;
    if (!read_pod(data, pos, magic) || magic != kMagic ||
        !read_pod(data, pos, ver) || ver != 1 ||
        !read_str(data, pos, mat.name) ||
        !read_pod(data, pos, mat.base_color) ||
        !read_pod(data, pos, mat.roughness) ||
        !read_pod(data, pos, mat.metallic) ||
        !read_pod(data, pos, mat.ao) ||
        !read_str(data, pos, mat.albedo_ktx2_path)) {
        return make_error(ErrorCode::InvalidFormat, "invalid .mat asset");
    }
    return mat;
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
