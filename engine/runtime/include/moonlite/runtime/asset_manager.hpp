#pragma once

#include "moonlite/anim/animation.hpp"
#include "moonlite/audio/audio_engine.hpp"
#include "moonlite/core/error.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/render/mesh_asset.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite {

enum class AssetType : uint8_t {
    Mesh = 0,
    Texture = 1,
    Animation = 2,
    Audio = 3,
    Material = 4,
};

enum class AssetState : uint8_t {
    Unloaded = 0,
    Loading = 1,
    Ready = 2,
    Failed = 3,
};

struct AssetHandle {
    uint32_t id{0};
    AssetType type{AssetType::Mesh};

    bool valid() const noexcept { return id != 0; }
    bool operator==(const AssetHandle&) const noexcept = default;
};

// Runtime Asset Manager with VFS + TaskGraph async loading, ref-counting,
// placeholder fallbacks, LRU eviction, and hot-reload invalidation.
class AssetManager {
public:
    AssetManager(Vfs& vfs, TaskGraph& tasks) noexcept;
    ~AssetManager() noexcept = default;

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    AssetHandle load_mesh(std::string_view path, bool async = true) noexcept;
    AssetHandle load_texture(std::string_view path, bool async = true) noexcept;
    AssetHandle load_animation(std::string_view path, bool async = true) noexcept;
    AssetHandle load_audio(std::string_view path, bool async = true) noexcept;

    void retain(AssetHandle h) noexcept;
    void release(AssetHandle h) noexcept;
    uint32_t ref_count(AssetHandle h) const noexcept;
    AssetState state(AssetHandle h) const noexcept;

    // Returns loaded asset or a safe fallback placeholder when Loading/Failed
    const render::MeshAsset* get_mesh(AssetHandle h) const noexcept;
    const render::Ktx2Texture* get_texture(AssetHandle h) const noexcept;
    const anim::AnimationClip* get_animation(AssetHandle h) const noexcept;
    const audio::AudioClipAsset* get_audio(AssetHandle h) const noexcept;

    // Hot-reload hook: reloads any loaded asset matching path
    bool invalidate_path(std::string_view path) noexcept;

    // Retries Loading entries whose files were requested through Vfs::request_async_file().
    void tick() noexcept;
    size_t loading_count() const noexcept;

    // Evicts assets with ref_count == 0 (oldest last_used_tick first).
    // Pass max_evict == 0 to evict all unused assets.
    size_t evict_unused(size_t max_evict = 0) noexcept;

    size_t loaded_count() const noexcept;
    size_t total_count() const noexcept;

private:
    struct Entry {
        uint32_t id{0};
        AssetType type{AssetType::Mesh};
        AssetState state{AssetState::Unloaded};
        std::string path;
        uint32_t refs{0};
        uint64_t last_used_tick{0};
        bool async_decode_pending{false};

        std::unique_ptr<render::MeshAsset> mesh;
        std::unique_ptr<render::Ktx2Texture> texture;
        std::unique_ptr<anim::AnimationClip> animation;
        std::unique_ptr<audio::AudioClipAsset> audio;
    };

    AssetHandle load_impl(AssetType type, std::string_view path, bool async) noexcept;
    void decode_entry(uint32_t id) noexcept;
    static std::string make_key(AssetType type, std::string_view path);

    Vfs& vfs_;
    TaskGraph& tasks_;
    mutable std::mutex mutex_;
    std::vector<std::unique_ptr<Entry>> entries_; // 1-indexed (slot 0 unused)
    std::unordered_map<std::string, uint32_t> path_to_id_;
    uint64_t access_tick_{0};

    render::MeshAsset placeholder_mesh_;
    render::Ktx2Texture placeholder_texture_;
};

} // namespace moonlite
