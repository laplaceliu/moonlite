#include "moonlite/runtime/asset_manager.hpp"

#include <algorithm>
#include <cstring>

namespace moonlite {

AssetManager::AssetManager(Vfs& vfs, TaskGraph& tasks) noexcept
    : vfs_(vfs),
      tasks_(tasks),
      placeholder_mesh_(render::MeshAsset::make_unit_cube()) {
    entries_.push_back(nullptr); // slot 0 reserved
    placeholder_texture_.pixel_width = 1;
    placeholder_texture_.pixel_height = 1;
    render::Ktx2Level lvl{};
    lvl.width = 1;
    lvl.height = 1;
    lvl.bytes = {std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    lvl.uncompressed_bytes = 4;
    placeholder_texture_.levels.push_back(std::move(lvl));
}

std::string AssetManager::make_key(AssetType type, std::string_view path) {
    std::string k;
    k.reserve(path.size() + 4);
    k.push_back(static_cast<char>('0' + static_cast<int>(type)));
    k.push_back(':');
    k.append(path);
    return k;
}

AssetHandle AssetManager::load_mesh(std::string_view path, bool async) noexcept {
    return load_impl(AssetType::Mesh, path, async);
}

AssetHandle AssetManager::load_texture(std::string_view path, bool async) noexcept {
    return load_impl(AssetType::Texture, path, async);
}

AssetHandle AssetManager::load_animation(std::string_view path, bool async) noexcept {
    return load_impl(AssetType::Animation, path, async);
}

AssetHandle AssetManager::load_audio(std::string_view path, bool async) noexcept {
    return load_impl(AssetType::Audio, path, async);
}

AssetHandle AssetManager::load_impl(AssetType type, std::string_view path, bool async) noexcept {
    if (path.empty()) return {};
    const std::string key = make_key(type, path);

    uint32_t id = 0;
    bool need_decode = false;
    {
        std::lock_guard lock(mutex_);
        if (auto it = path_to_id_.find(key); it != path_to_id_.end()) {
            id = it->second;
            auto& e = entries_[id];
            if (e) {
                ++e->refs;
                e->last_used_tick = ++access_tick_;
                if (e->state == AssetState::Unloaded) {
                    e->state = AssetState::Loading;
                    need_decode = true;
                }
            }
        } else {
            id = static_cast<uint32_t>(entries_.size());
            auto entry = std::make_unique<Entry>();
            entry->id = id;
            entry->type = type;
            entry->state = AssetState::Loading;
            entry->path = std::string(path);
            entry->refs = 1;
            entry->last_used_tick = ++access_tick_;
            entries_.push_back(std::move(entry));
            path_to_id_.emplace(key, id);
            need_decode = true;
        }
    }

    if (need_decode) {
        if (async) {
            {
                std::lock_guard lock(mutex_);
                if (id < entries_.size() && entries_[id]) entries_[id]->async_decode_pending = true;
            }
            (void)tasks_.add_task("AssetDecode", [this, id]() -> Result<TaskState> {
                decode_entry(id);
                {
                    std::lock_guard lock(mutex_);
                    if (id < entries_.size() && entries_[id]) entries_[id]->async_decode_pending = false;
                }
                return TaskState::Completed;
            });
        } else {
            decode_entry(id);
        }
    }
    return AssetHandle{id, type};
}

void AssetManager::decode_entry(uint32_t id) noexcept {
    AssetType type{};
    std::string path;
    {
        std::lock_guard lock(mutex_);
        if (id == 0 || id >= entries_.size() || !entries_[id]) return;
        type = entries_[id]->type;
        path = entries_[id]->path;
    }

    auto raw = vfs_.read_file(path);
    if (!raw) {
        if (raw.error().code == ErrorCode::NotFound) {
            // Keep the entry in Loading and ask the host bridge to fetch it asynchronously.
            vfs_.request_async_file(path);
            return;
        }
        std::lock_guard lock(mutex_);
        if (id < entries_.size() && entries_[id]) {
            entries_[id]->state = AssetState::Failed;
        }
        return;
    }

    switch (type) {
    case AssetType::Mesh: {
        auto parsed = render::MeshAsset::deserialize(*raw);
        std::lock_guard lock(mutex_);
        if (id < entries_.size() && entries_[id]) {
            if (parsed) {
                entries_[id]->mesh = std::make_unique<render::MeshAsset>(std::move(*parsed));
                entries_[id]->state = AssetState::Ready;
            } else {
                entries_[id]->state = AssetState::Failed;
            }
        }
        break;
    }
    case AssetType::Texture: {
        auto parsed = render::Ktx2Texture::parse(*raw);
        std::lock_guard lock(mutex_);
        if (id < entries_.size() && entries_[id]) {
            if (parsed) {
                entries_[id]->texture = std::make_unique<render::Ktx2Texture>(std::move(*parsed));
                entries_[id]->state = AssetState::Ready;
            } else {
                entries_[id]->state = AssetState::Failed;
            }
        }
        break;
    }
    case AssetType::Animation: {
        auto parsed = anim::AnimationClip::deserialize(*raw);
        std::lock_guard lock(mutex_);
        if (id < entries_.size() && entries_[id]) {
            if (parsed) {
                entries_[id]->animation = std::make_unique<anim::AnimationClip>(std::move(*parsed));
                entries_[id]->state = AssetState::Ready;
            } else {
                entries_[id]->state = AssetState::Failed;
            }
        }
        break;
    }
    case AssetType::Audio: {
        auto parsed = audio::AudioClipAsset::decode_wav(*raw);
        std::lock_guard lock(mutex_);
        if (id < entries_.size() && entries_[id]) {
            if (parsed) {
                entries_[id]->audio = std::make_unique<audio::AudioClipAsset>(std::move(*parsed));
                entries_[id]->state = AssetState::Ready;
            } else {
                entries_[id]->state = AssetState::Failed;
            }
        }
        break;
    }
    case AssetType::Material: {
        std::lock_guard lock(mutex_);
        if (id < entries_.size() && entries_[id]) entries_[id]->state = AssetState::Failed;
        break;
    }
    }
}

void AssetManager::retain(AssetHandle h) noexcept {
    std::lock_guard lock(mutex_);
    if (h.id == 0 || h.id >= entries_.size() || !entries_[h.id]) return;
    ++entries_[h.id]->refs;
    entries_[h.id]->last_used_tick = ++access_tick_;
}

void AssetManager::release(AssetHandle h) noexcept {
    std::lock_guard lock(mutex_);
    if (h.id == 0 || h.id >= entries_.size() || !entries_[h.id]) return;
    if (entries_[h.id]->refs > 0) --entries_[h.id]->refs;
}

uint32_t AssetManager::ref_count(AssetHandle h) const noexcept {
    std::lock_guard lock(mutex_);
    if (h.id == 0 || h.id >= entries_.size() || !entries_[h.id]) return 0;
    return entries_[h.id]->refs;
}

AssetState AssetManager::state(AssetHandle h) const noexcept {
    std::lock_guard lock(mutex_);
    if (h.id == 0 || h.id >= entries_.size() || !entries_[h.id]) return AssetState::Unloaded;
    return entries_[h.id]->state;
}

const render::MeshAsset* AssetManager::get_mesh(AssetHandle h) const noexcept {
    std::lock_guard lock(mutex_);
    if (h.id > 0 && h.id < entries_.size() && entries_[h.id] &&
        entries_[h.id]->type == AssetType::Mesh &&
        entries_[h.id]->state == AssetState::Ready && entries_[h.id]->mesh) {
        return entries_[h.id]->mesh.get();
    }
    return &placeholder_mesh_;
}

const render::Ktx2Texture* AssetManager::get_texture(AssetHandle h) const noexcept {
    std::lock_guard lock(mutex_);
    if (h.id > 0 && h.id < entries_.size() && entries_[h.id] &&
        entries_[h.id]->type == AssetType::Texture &&
        entries_[h.id]->state == AssetState::Ready && entries_[h.id]->texture) {
        return entries_[h.id]->texture.get();
    }
    return &placeholder_texture_;
}

const anim::AnimationClip* AssetManager::get_animation(AssetHandle h) const noexcept {
    std::lock_guard lock(mutex_);
    if (h.id > 0 && h.id < entries_.size() && entries_[h.id] &&
        entries_[h.id]->type == AssetType::Animation &&
        entries_[h.id]->state == AssetState::Ready && entries_[h.id]->animation) {
        return entries_[h.id]->animation.get();
    }
    return nullptr;
}

const audio::AudioClipAsset* AssetManager::get_audio(AssetHandle h) const noexcept {
    std::lock_guard lock(mutex_);
    if (h.id > 0 && h.id < entries_.size() && entries_[h.id] &&
        entries_[h.id]->type == AssetType::Audio &&
        entries_[h.id]->state == AssetState::Ready && entries_[h.id]->audio) {
        return entries_[h.id]->audio.get();
    }
    return nullptr;
}

bool AssetManager::invalidate_path(std::string_view path) noexcept {
    std::vector<uint32_t> to_reload;
    {
        std::lock_guard lock(mutex_);
        for (size_t i = 1; i < entries_.size(); ++i) {
            if (entries_[i] && entries_[i]->path == path) {
                entries_[i]->state = AssetState::Loading;
                to_reload.push_back(static_cast<uint32_t>(i));
            }
        }
    }
    for (uint32_t id : to_reload) {
        decode_entry(id);
    }
    return !to_reload.empty();
}

void AssetManager::tick() noexcept {
    std::vector<std::pair<uint32_t, std::string>> loading;
    {
        std::lock_guard lock(mutex_);
        for (size_t i = 1; i < entries_.size(); ++i) {
            if (entries_[i] && entries_[i]->state == AssetState::Loading &&
                !entries_[i]->async_decode_pending) {
                loading.emplace_back(static_cast<uint32_t>(i), entries_[i]->path);
            }
        }
    }
    for (const auto& [id, path] : loading) {
        if (vfs_.exists(path)) {
            decode_entry(id);
        } else {
            vfs_.request_async_file(path);
        }
    }
}

size_t AssetManager::loading_count() const noexcept {
    std::lock_guard lock(mutex_);
    size_t n = 0;
    for (size_t i = 1; i < entries_.size(); ++i) {
        if (entries_[i] && entries_[i]->state == AssetState::Loading) ++n;
    }
    return n;
}

size_t AssetManager::evict_unused(size_t max_evict) noexcept {
    std::lock_guard lock(mutex_);
    std::vector<std::pair<uint64_t, uint32_t>> candidates;
    for (size_t i = 1; i < entries_.size(); ++i) {
        if (entries_[i] && entries_[i]->refs == 0 && entries_[i]->state != AssetState::Unloaded) {
            candidates.emplace_back(entries_[i]->last_used_tick, static_cast<uint32_t>(i));
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    size_t evicted = 0;
    for (const auto& [tick, id] : candidates) {
        (void)tick;
        if (max_evict > 0 && evicted >= max_evict) break;
        auto& e = entries_[id];
        e->mesh.reset();
        e->texture.reset();
        e->animation.reset();
        e->audio.reset();
        e->state = AssetState::Unloaded;
        ++evicted;
    }
    return evicted;
}

size_t AssetManager::loaded_count() const noexcept {
    std::lock_guard lock(mutex_);
    size_t n = 0;
    for (size_t i = 1; i < entries_.size(); ++i) {
        if (entries_[i] && entries_[i]->state == AssetState::Ready) ++n;
    }
    return n;
}

size_t AssetManager::total_count() const noexcept {
    std::lock_guard lock(mutex_);
    return entries_.size() > 0 ? entries_.size() - 1 : 0;
}

} // namespace moonlite
