#pragma once

#include "moonlite/core/memory.hpp"
#include "moonlite/ecs/components.hpp"
#include "moonlite/ecs/entity.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace moonlite {

struct ArchetypeSignature {
    std::vector<ComponentId> ids; // sorted, unique

    bool operator==(const ArchetypeSignature& o) const noexcept { return ids == o.ids; }
    bool contains(ComponentId id) const noexcept;
    ArchetypeSignature with_added(ComponentId id) const noexcept;
    ArchetypeSignature with_removed(ComponentId id) const noexcept;
};

struct ColumnLayout {
    ComponentId id{0};
    size_t elem_size{0};
    size_t elem_align{1};
    size_t offset_in_chunk{0};
};

struct Archetype {
    uint32_t id{0};
    ArchetypeSignature signature;
    std::vector<ColumnLayout> columns;
    uint16_t chunk_capacity{0};
    std::vector<std::byte*> chunks; // 16 KB, 64-byte aligned slabs from SlabPool
    std::vector<uint16_t> chunk_counts;

    int32_t find_column(ComponentId comp_id) const noexcept;

    EntityId* chunk_entities(size_t chunk_idx) noexcept {
        return reinterpret_cast<EntityId*>(chunks[chunk_idx]);
    }
    const EntityId* chunk_entities(size_t chunk_idx) const noexcept {
        return reinterpret_cast<const EntityId*>(chunks[chunk_idx]);
    }

    std::byte* column_ptr(size_t chunk_idx, int32_t col_idx) noexcept {
        return chunks[chunk_idx] + columns[static_cast<size_t>(col_idx)].offset_in_chunk;
    }
    const std::byte* column_ptr(size_t chunk_idx, int32_t col_idx) const noexcept {
        return chunks[chunk_idx] + columns[static_cast<size_t>(col_idx)].offset_in_chunk;
    }
};

} // namespace moonlite
