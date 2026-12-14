#include "moonlite/rhi/rhi_device.hpp"
#include "moonlite/core/hash.hpp"

#include <algorithm>
#include <cstring>

namespace moonlite::rhi {

RhiBufferHandle RhiDevice::create_buffer(BufferDesc desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(buffers_.size());
    buffers_.push_back(BufferSlot{std::move(desc), true, stats_.device_generation, 0});
    ++stats_.live_buffers;
    return RhiBufferHandle{id};
}

RhiTextureHandle RhiDevice::create_texture(TextureDesc desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(textures_.size());
    textures_.push_back(TextureSlot{std::move(desc), true, stats_.device_generation, 0});
    ++stats_.live_textures;
    return RhiTextureHandle{id};
}

Result<RhiPipelineHandle> RhiDevice::create_pipeline_async(PipelineDesc desc) noexcept {
    if (desc.state_hash == 0) {
        desc.state_hash = fnv1a_64(desc.label) ^ fnv1a_64(desc.wgsl_source);
    }
    // Check pipeline state cache
    for (uint32_t i = 1; i < pipelines_.size(); ++i) {
        if (pipelines_[i].ready && pipelines_[i].desc.state_hash == desc.state_hash) {
            return RhiPipelineHandle{i};
        }
    }
    const uint32_t id = static_cast<uint32_t>(pipelines_.size());
    pipelines_.push_back(PipelineSlot{std::move(desc), true, stats_.device_generation});
    ++stats_.live_pipelines;
    return RhiPipelineHandle{id};
}

void RhiDevice::destroy_buffer(RhiBufferHandle h) noexcept {
    if (h.id == 0 || h.id >= buffers_.size()) return;
    if (buffers_[h.id].alive) {
        buffers_[h.id].alive = false;
        buffers_[h.id].desc.initial_data.clear();
        if (stats_.live_buffers > 0) --stats_.live_buffers;
    }
}

void RhiDevice::destroy_texture(RhiTextureHandle h) noexcept {
    if (h.id == 0 || h.id >= textures_.size()) return;
    if (textures_[h.id].alive) {
        textures_[h.id].alive = false;
        if (stats_.live_textures > 0) --stats_.live_textures;
    }
}

VoidResult RhiDevice::write_buffer(RhiBufferHandle h, uint64_t offset, std::span<const std::byte> data) noexcept {
    if (!is_buffer_alive(h)) {
        return make_error(ErrorCode::ResourceDestroyed, "buffer destroyed or invalid");
    }
    auto& slot = buffers_[h.id];
    if (offset > slot.desc.size || data.size() > slot.desc.size - offset) {
        return make_error(ErrorCode::OutOfBounds, "write_buffer out of bounds");
    }
    if (slot.desc.initial_data.size() < slot.desc.size) {
        slot.desc.initial_data.resize(static_cast<size_t>(slot.desc.size));
    }
    if (!data.empty()) {
        std::memcpy(slot.desc.initial_data.data() + offset, data.data(), data.size());
    }
    return {};
}

VoidResult RhiDevice::handle_device_lost() noexcept {
    ++stats_.device_generation;
    ++stats_.rebuild_count;

    for (size_t i = 1; i < buffers_.size(); ++i) {
        if (buffers_[i].alive) {
            buffers_[i].device_gen = stats_.device_generation;
        }
    }
    for (size_t i = 1; i < textures_.size(); ++i) {
        if (textures_[i].alive) {
            textures_[i].device_gen = stats_.device_generation;
        }
    }
    for (size_t i = 1; i < pipelines_.size(); ++i) {
        if (pipelines_[i].ready) {
            pipelines_[i].device_gen = stats_.device_generation;
        }
    }

    if (on_reset_) {
        on_reset_(stats_.device_generation);
    }
    return {};
}

bool RhiDevice::is_buffer_alive(RhiBufferHandle h) const noexcept {
    return h.id != 0 && h.id < buffers_.size() && buffers_[h.id].alive;
}

bool RhiDevice::is_texture_alive(RhiTextureHandle h) const noexcept {
    return h.id != 0 && h.id < textures_.size() && textures_[h.id].alive;
}

bool RhiDevice::is_pipeline_ready(RhiPipelineHandle h) const noexcept {
    return h.id != 0 && h.id < pipelines_.size() && pipelines_[h.id].ready;
}

uint32_t RhiDevice::resource_generation(RhiBufferHandle h) const noexcept {
    if (h.id == 0 || h.id >= buffers_.size()) return 0;
    return buffers_[h.id].device_gen;
}

void RhiDevice::add_script_ref(uint32_t resource_id) noexcept {
    if (resource_id != 0 && resource_id < textures_.size()) {
        ++textures_[resource_id].script_refs;
    }
}

void RhiDevice::release_script_ref(uint32_t resource_id) noexcept {
    if (resource_id != 0 && resource_id < textures_.size() && textures_[resource_id].script_refs > 0) {
        --textures_[resource_id].script_refs;
    }
}

void RhiDevice::explicit_destroy(uint32_t resource_id) noexcept {
    destroy_texture(RhiTextureHandle{resource_id});
}

bool RhiDevice::is_alive(uint32_t resource_id) const noexcept {
    return is_texture_alive(RhiTextureHandle{resource_id});
}

} // namespace moonlite::rhi
