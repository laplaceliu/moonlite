#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/ecs/world.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::forge {

struct CdcChunkInfo {
    uint64_t offset{0};
    uint64_t size{0};
    Hash256 blake3{};
};

struct PublishBundleResult {
    std::string gpak_path;
    std::string manifest_path;
    uint32_t gpak_chunks{0};
    uint32_t fastcdc_chunks{0};
    uint64_t total_bytes{0};
    Hash256 gpak_blake3{};
};

// FastCDC content-defined chunking (4KB min, 16KB avg, 64KB max)
std::vector<CdcChunkInfo> fastcdc_split(std::span<const std::byte> data,
                                        uint32_t min_sz = 4096,
                                        uint32_t avg_sz = 16384,
                                        uint32_t max_sz = 65536) noexcept;

// Pack & publish a project directory into a Zstd .gpak + FastCDC delta chunks + publish_manifest.json (with SRI hash)
Result<PublishBundleResult> publish_gpak_bundle(std::string_view project_dir,
                                                std::string_view out_dir,
                                                std::string_view entry_module = "main") noexcept;

// Scene & Material document serialization (for .scene / .mat IDE persistence & Play-mode ECS snapshot)
struct SceneEntityDesc {
    std::string name;
    Transform transform;
    bool has_mesh{false};
    uint32_t mesh_id{0};
    uint32_t material_id{0};
    bool has_velocity{false};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
};

struct SceneDocument {
    static constexpr uint32_t kMagic = 0x4E43534Du; // "MSCN"
    std::string name{"MainScene"};
    std::vector<SceneEntityDesc> entities;

    static SceneDocument capture_from_world(EcsWorld& world, std::string scene_name = "Scene") noexcept;
    void restore_to_world(EcsWorld& world) const noexcept;
    Result<std::vector<std::byte>> serialize() const noexcept;
    static Result<SceneDocument> deserialize(std::span<const std::byte> data) noexcept;
};

struct MaterialAssetDoc {
    static constexpr uint32_t kMagic = 0x54414D4Du; // "MMAT"
    std::string name{"DefaultPbr"};
    float base_color[4]{0.8f, 0.8f, 0.8f, 1.0f};
    float roughness{0.4f};
    float metallic{0.0f};
    float ao{1.0f};
    std::string albedo_ktx2_path;

    Result<std::vector<std::byte>> serialize() const noexcept;
    static Result<MaterialAssetDoc> deserialize(std::span<const std::byte> data) noexcept;
};

// IDE Play-Mode snapshot & rollback controller (engine_design.md Part II §4)
class PlayModeSession {
public:
    bool enter_play(EcsWorld& world) noexcept;
    bool exit_play_rollback(EcsWorld& world) noexcept;
    bool is_playing() const noexcept { return playing_; }

private:
    bool playing_{false};
    SceneDocument pre_play_snapshot_;
};

// Reversible command history stack for Inspector / Gizmo undo & redo
class UndoCommand {
public:
    virtual ~UndoCommand() noexcept = default;
    virtual std::string_view label() const noexcept = 0;
    virtual void execute() noexcept = 0;
    virtual void undo() noexcept = 0;
};

class SetTransformCommand final : public UndoCommand {
public:
    SetTransformCommand(EcsWorld& world, EntityId id, Transform old_t, Transform new_t) noexcept
        : world_(world), id_(id), old_t_(old_t), new_t_(new_t) {}

    std::string_view label() const noexcept override { return "SetTransform"; }
    void execute() noexcept override {
        if (auto* t = world_.try_get_mut<Transform>(id_)) *t = new_t_;
    }
    void undo() noexcept override {
        if (auto* t = world_.try_get_mut<Transform>(id_)) *t = old_t_;
    }

private:
    EcsWorld& world_;
    EntityId id_;
    Transform old_t_;
    Transform new_t_;
};

class UndoHistory {
public:
    void push_and_execute(std::unique_ptr<UndoCommand> cmd) noexcept;
    bool can_undo() const noexcept { return cursor_ > 0; }
    bool can_redo() const noexcept { return cursor_ < stack_.size(); }
    bool undo() noexcept;
    bool redo() noexcept;
    void clear() noexcept { stack_.clear(); cursor_ = 0; }

private:
    std::vector<std::unique_ptr<UndoCommand>> stack_;
    size_t cursor_{0};
};

} // namespace moonlite::forge
