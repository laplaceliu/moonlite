#include "moonlite/ecs/world.hpp"

#include <algorithm>
#include <cstring>

namespace moonlite {

namespace {
size_t align_up(size_t val, size_t align) noexcept {
    const size_t mask = align - 1;
    return (val + mask) & ~mask;
}
} // namespace

// ---------------- CommandQueue ----------------

CommandQueue::SegmentToken CommandQueue::begin_segment() noexcept {
    return SegmentToken{
        staging_cmds_.size(),
        staging_payloads_.size(),
        staging_reserved_.size(),
        true,
    };
}

void CommandQueue::commit_segment(const SegmentToken& token) noexcept {
    if (!token.active) return;
    const size_t base_payload = committed_payloads_.size();
    if (staging_payloads_.size() > token.payload_start) {
        committed_payloads_.insert(
            committed_payloads_.end(),
            staging_payloads_.begin() + static_cast<ptrdiff_t>(token.payload_start),
            staging_payloads_.end());
    }
    for (size_t i = token.cmd_start; i < staging_cmds_.size(); ++i) {
        Command cmd = staging_cmds_[i];
        if (cmd.payload_size > 0) {
            cmd.payload_offset = static_cast<uint32_t>(base_payload + (cmd.payload_offset - token.payload_start));
        }
        committed_cmds_.push_back(cmd);
    }
    staging_cmds_.resize(token.cmd_start);
    staging_payloads_.resize(token.payload_start);
    staging_reserved_.resize(token.reserved_start);
}

void CommandQueue::rollback_segment(const SegmentToken& token, EcsWorld& world) noexcept {
    if (!token.active) return;
    for (size_t i = token.reserved_start; i < staging_reserved_.size(); ++i) {
        world.release_reserved(staging_reserved_[i]);
    }
    staging_cmds_.resize(token.cmd_start);
    staging_payloads_.resize(token.payload_start);
    staging_reserved_.resize(token.reserved_start);
}

EntityId CommandQueue::defer_spawn(EcsWorld& world) noexcept {
    const EntityId id = world.reserve_entity();
    if (id.is_null()) return id;
    staging_reserved_.push_back(id);
    staging_cmds_.push_back(Command{Op::Spawn, id, 0, 0, 0});
    return id;
}

void CommandQueue::defer_destroy(EntityId id) noexcept {
    staging_cmds_.push_back(Command{Op::Destroy, id, 0, 0, 0});
}

void CommandQueue::defer_add_component(EntityId id, ComponentId comp_id, std::span<const std::byte> data) noexcept {
    const uint32_t offset = static_cast<uint32_t>(staging_payloads_.size());
    const uint32_t size = static_cast<uint32_t>(data.size());
    staging_payloads_.insert(staging_payloads_.end(), data.begin(), data.end());
    staging_cmds_.push_back(Command{Op::AddComponent, id, comp_id, offset, size});
}

void CommandQueue::defer_remove_component(EntityId id, ComponentId comp_id) noexcept {
    staging_cmds_.push_back(Command{Op::RemoveComponent, id, comp_id, 0, 0});
}

void CommandQueue::flush_sync_point(EcsWorld& world) noexcept {
    for (const Command& cmd : committed_cmds_) {
        switch (cmd.op) {
        case Op::Spawn:
            world.materialize_reserved(cmd.entity);
            break;
        case Op::Destroy:
            world.destroy(cmd.entity);
            break;
        case Op::AddComponent: {
            const std::span<const std::byte> data(
                committed_payloads_.data() + cmd.payload_offset, cmd.payload_size);
            world.add_component_raw(cmd.entity, cmd.comp_id, data);
            break;
        }
        case Op::RemoveComponent:
            world.remove_component_raw(cmd.entity, cmd.comp_id);
            break;
        }
    }
    committed_cmds_.clear();
    committed_payloads_.clear();
}

// ---------------- EcsWorld ----------------

EcsWorld::EcsWorld(SlabPool* external_slab) noexcept
    : slab_(external_slab) {
    if (!slab_) {
        slab_ = new (std::nothrow) SlabPool(16);
        owns_slab_ = true;
    }
    // Index 0 is reserved (null EntityId has index=0, gen=0)
    records_.push_back(EntityRecord{});
    // Create Archetype 0 (empty signature)
    get_or_create_archetype(ArchetypeSignature{});
}

EcsWorld::~EcsWorld() noexcept {
    if (slab_) {
        for (Archetype& arch : archetypes_) {
            for (std::byte* chunk : arch.chunks) {
                slab_->release_chunk(chunk);
            }
        }
    }
    if (owns_slab_) {
        delete slab_;
    }
}

uint32_t EcsWorld::get_or_create_archetype(const ArchetypeSignature& sig) noexcept {
    for (const Archetype& arch : archetypes_) {
        if (arch.signature == sig) {
            return arch.id;
        }
    }

    Archetype arch;
    arch.id = static_cast<uint32_t>(archetypes_.size());
    arch.signature = sig;

    const auto& reg = ComponentRegistry::instance();
    size_t per_entity_bytes = sizeof(EntityId);
    for (ComponentId cid : sig.ids) {
        const ComponentTypeInfo* info = reg.find(cid);
        if (!info) continue;
        per_entity_bytes += info->size;
    }

    // Compute chunk capacity within 16 KB accounting for per-column alignment padding
    size_t max_align_slack = 64;
    for (ComponentId cid : sig.ids) {
        if (const ComponentTypeInfo* info = reg.find(cid)) {
            max_align_slack += std::max<size_t>(info->alignment, 16);
        }
    }
    const size_t usable = SlabPool::kChunkSize > max_align_slack ? (SlabPool::kChunkSize - max_align_slack) : 64;
    uint16_t cap = static_cast<uint16_t>(std::max<size_t>(1, usable / std::max<size_t>(per_entity_bytes, 1)));

    // Verify offsets fit within 16 KB, shrink cap if needed
    while (cap > 1) {
        size_t offset = sizeof(EntityId) * cap;
        for (ComponentId cid : sig.ids) {
            const ComponentTypeInfo* info = reg.find(cid);
            if (!info) continue;
            const size_t align = std::max<size_t>(info->alignment, 16);
            offset = align_up(offset, align) + info->size * cap;
        }
        if (offset <= SlabPool::kChunkSize) break;
        --cap;
    }

    arch.chunk_capacity = cap;
    size_t offset = sizeof(EntityId) * cap;
    for (ComponentId cid : sig.ids) {
        const ComponentTypeInfo* info = reg.find(cid);
        if (!info) continue;
        const size_t align = std::max<size_t>(info->alignment, 16);
        offset = align_up(offset, align);
        arch.columns.push_back(ColumnLayout{cid, info->size, align, offset});
        offset += info->size * cap;
    }

    archetypes_.push_back(std::move(arch));
    return archetypes_.back().id;
}

void EcsWorld::insert_into_archetype(uint32_t arch_id, EntityId id) noexcept {
    Archetype& arch = archetypes_[arch_id];
    uint32_t chunk_idx = UINT32_MAX;
    for (size_t i = 0; i < arch.chunks.size(); ++i) {
        if (arch.chunk_counts[i] < arch.chunk_capacity) {
            chunk_idx = static_cast<uint32_t>(i);
            break;
        }
    }
    if (chunk_idx == UINT32_MAX) {
        auto* raw = static_cast<std::byte*>(slab_->acquire_chunk());
        if (!raw) return;
        std::memset(raw, 0, SlabPool::kChunkSize);
        chunk_idx = static_cast<uint32_t>(arch.chunks.size());
        arch.chunks.push_back(raw);
        arch.chunk_counts.push_back(0);
    }

    const uint16_t slot = arch.chunk_counts[chunk_idx]++;
    arch.chunk_entities(chunk_idx)[slot] = id;

    EntityRecord& rec = records_[id.index];
    rec.archetype_id = arch_id;
    rec.chunk_idx = chunk_idx;
    rec.slot_in_chunk = slot;
}

void EcsWorld::swap_remove_from_archetype(EntityRecord& rec) noexcept {
    Archetype& arch = archetypes_[rec.archetype_id];
    const uint32_t cidx = rec.chunk_idx;
    const uint16_t slot = rec.slot_in_chunk;
    const uint16_t last = static_cast<uint16_t>(arch.chunk_counts[cidx] - 1);

    if (slot != last) {
        EntityId* entities = arch.chunk_entities(cidx);
        const EntityId moved_id = entities[last];
        entities[slot] = moved_id;

        for (size_t ci = 0; ci < arch.columns.size(); ++ci) {
            std::byte* col = arch.column_ptr(cidx, static_cast<int32_t>(ci));
            const size_t sz = arch.columns[ci].elem_size;
            std::memcpy(col + slot * sz, col + last * sz, sz);
        }

        records_[moved_id.index].chunk_idx = cidx;
        records_[moved_id.index].slot_in_chunk = slot;
    }

    arch.chunk_counts[cidx] = last;
}

EntityId EcsWorld::reserve_entity() noexcept {
    uint32_t index = 0;
    uint16_t gen = 1;

    if (!free_list_.empty()) {
        index = free_list_.back();
        free_list_.pop_back();
        gen = records_[index].generation;
    } else {
        if (records_.size() > EntityId::kIndexMask) {
            return EntityId::null();
        }
        index = static_cast<uint32_t>(records_.size());
        records_.push_back(EntityRecord{});
        records_[index].generation = 1;
        gen = 1;
    }

    EntityRecord& rec = records_[index];
    rec.alive = false;
    rec.reserved = true;
    rec.archetype_id = 0;
    rec.chunk_idx = 0;
    rec.slot_in_chunk = 0;

    return EntityId{index, gen};
}

void EcsWorld::materialize_reserved(EntityId id) noexcept {
    if (id.gen == 0 || id.index >= records_.size()) return;
    EntityRecord& rec = records_[id.index];
    if (!rec.reserved || rec.generation != id.gen) return;
    rec.reserved = false;
    rec.alive = true;
    insert_into_archetype(0, id);
    ++alive_count_;
}

void EcsWorld::release_reserved(EntityId id) noexcept {
    if (id.gen == 0 || id.index >= records_.size()) return;
    EntityRecord& rec = records_[id.index];
    if (!rec.reserved || rec.generation != id.gen) return;
    rec.reserved = false;

    if (rec.generation >= EntityId::kMaxGen) {
        rec.quarantined = true;
        ++quarantined_count_;
    } else {
        ++rec.generation;
        free_list_.push_back(id.index);
    }
}

EntityId EcsWorld::spawn() noexcept {
    const EntityId id = reserve_entity();
    if (!id.is_null()) {
        materialize_reserved(id);
    }
    return id;
}

bool EcsWorld::destroy(EntityId id) noexcept {
    if (!is_alive(id)) return false;
    EntityRecord& rec = records_[id.index];
    swap_remove_from_archetype(rec);
    rec.alive = false;
    rec.reserved = false;
    if (alive_count_ > 0) --alive_count_;

    // Generation wraparound protection (ecs_luau_binding.md §1.1):
    // After 4095 reuses, quarantine slot permanently so old handles never resurrect.
    if (rec.generation >= EntityId::kMaxGen) {
        rec.quarantined = true;
        ++quarantined_count_;
    } else {
        ++rec.generation;
        free_list_.push_back(id.index);
    }
    return true;
}

bool EcsWorld::add_component_raw(EntityId id, ComponentId comp_id, std::span<const std::byte> data) noexcept {
    if (!is_alive(id)) return false;
    const ComponentTypeInfo* info = ComponentRegistry::instance().find(comp_id);
    if (!info || data.size() != info->size) return false;

    EntityRecord& rec = records_[id.index];
    const uint32_t old_arch_id = rec.archetype_id;
    const int32_t existing_col = archetypes_[old_arch_id].find_column(comp_id);
    if (existing_col >= 0) {
        std::byte* dst = archetypes_[old_arch_id].column_ptr(rec.chunk_idx, existing_col) +
                         rec.slot_in_chunk * info->size;
        std::memcpy(dst, data.data(), data.size());
        return true;
    }

    const ArchetypeSignature new_sig = archetypes_[old_arch_id].signature.with_added(comp_id);
    const uint32_t new_arch_id = get_or_create_archetype(new_sig);

    const uint32_t old_chunk = rec.chunk_idx;
    const uint16_t old_slot = rec.slot_in_chunk;

    // Insert into new archetype (updates rec.archetype_id, rec.chunk_idx, rec.slot_in_chunk)
    insert_into_archetype(new_arch_id, id);

    Archetype& old_arch = archetypes_[old_arch_id];
    Archetype& new_arch = archetypes_[new_arch_id];
    const uint32_t new_chunk = rec.chunk_idx;
    const uint16_t new_slot = rec.slot_in_chunk;

    // Copy overlapping components
    for (size_t ci = 0; ci < old_arch.columns.size(); ++ci) {
        const ComponentId cid = old_arch.columns[ci].id;
        const size_t sz = old_arch.columns[ci].elem_size;
        const int32_t new_ci = new_arch.find_column(cid);
        if (new_ci >= 0) {
            const std::byte* src = old_arch.column_ptr(old_chunk, static_cast<int32_t>(ci)) + old_slot * sz;
            std::byte* dst = new_arch.column_ptr(new_chunk, new_ci) + new_slot * sz;
            std::memcpy(dst, src, sz);
        }
    }

    // Write added component
    const int32_t added_col = new_arch.find_column(comp_id);
    if (added_col >= 0) {
        std::byte* dst = new_arch.column_ptr(new_chunk, added_col) + new_slot * info->size;
        std::memcpy(dst, data.data(), data.size());
    }

    // Remove from old archetype using saved old location
    EntityRecord tmp_old{};
    tmp_old.archetype_id = old_arch_id;
    tmp_old.chunk_idx = old_chunk;
    tmp_old.slot_in_chunk = old_slot;
    swap_remove_from_archetype(tmp_old);

    return true;
}

bool EcsWorld::remove_component_raw(EntityId id, ComponentId comp_id) noexcept {
    if (!is_alive(id)) return false;
    EntityRecord& rec = records_[id.index];
    const uint32_t old_arch_id = rec.archetype_id;
    if (archetypes_[old_arch_id].find_column(comp_id) < 0) return false;

    const ArchetypeSignature new_sig = archetypes_[old_arch_id].signature.with_removed(comp_id);
    const uint32_t new_arch_id = get_or_create_archetype(new_sig);

    const uint32_t old_chunk = rec.chunk_idx;
    const uint16_t old_slot = rec.slot_in_chunk;

    insert_into_archetype(new_arch_id, id);

    Archetype& old_arch = archetypes_[old_arch_id];
    Archetype& new_arch = archetypes_[new_arch_id];
    const uint32_t new_chunk = rec.chunk_idx;
    const uint16_t new_slot = rec.slot_in_chunk;

    for (size_t ci = 0; ci < new_arch.columns.size(); ++ci) {
        const ComponentId cid = new_arch.columns[ci].id;
        const size_t sz = new_arch.columns[ci].elem_size;
        const int32_t old_ci = old_arch.find_column(cid);
        if (old_ci >= 0) {
            const std::byte* src = old_arch.column_ptr(old_chunk, old_ci) + old_slot * sz;
            std::byte* dst = new_arch.column_ptr(new_chunk, static_cast<int32_t>(ci)) + new_slot * sz;
            std::memcpy(dst, src, sz);
        }
    }

    EntityRecord tmp_old{};
    tmp_old.archetype_id = old_arch_id;
    tmp_old.chunk_idx = old_chunk;
    tmp_old.slot_in_chunk = old_slot;
    swap_remove_from_archetype(tmp_old);

    return true;
}

const std::byte* EcsWorld::try_get_raw(EntityId id, ComponentId comp_id) const noexcept {
    if (!is_alive(id)) return nullptr;
    const EntityRecord& rec = records_[id.index];
    const Archetype& arch = archetypes_[rec.archetype_id];
    const int32_t col = arch.find_column(comp_id);
    if (col < 0) return nullptr;
    return arch.column_ptr(rec.chunk_idx, col) + rec.slot_in_chunk * arch.columns[static_cast<size_t>(col)].elem_size;
}

std::byte* EcsWorld::try_get_mut_raw(EntityId id, ComponentId comp_id) noexcept {
    if (!is_alive(id)) return nullptr;
    const EntityRecord& rec = records_[id.index];
    Archetype& arch = archetypes_[rec.archetype_id];
    const int32_t col = arch.find_column(comp_id);
    if (col < 0) return nullptr;
    return arch.column_ptr(rec.chunk_idx, col) + rec.slot_in_chunk * arch.columns[static_cast<size_t>(col)].elem_size;
}

} // namespace moonlite
