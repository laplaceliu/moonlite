#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/memory.hpp"
#include "moonlite/ecs/archetype.hpp"
#include "moonlite/ecs/components.hpp"
#include "moonlite/ecs/entity.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <tuple>
#include <vector>

namespace moonlite {

struct EntityRecord {
    uint32_t archetype_id{0};
    uint32_t chunk_idx{0};
    uint16_t slot_in_chunk{0};
    uint16_t generation{0};
    bool alive{false};
    bool reserved{false};
    bool quarantined{false};
};

class EcsWorld;

// Segmented Deferred Command Queue (ecs_luau_binding.md §3.5)
// Structural mutations from Luau scripts are recorded into per-script segments.
// On clean return: commit_segment(); on script error/interrupt: rollback_segment().
// Committed segments are executed atomically at system sync points.
class CommandQueue {
public:
    enum class Op : uint8_t {
        Spawn = 0,
        Destroy,
        AddComponent,
        RemoveComponent,
    };

    struct Command {
        Op op{Op::Spawn};
        EntityId entity{EntityId::null()};
        ComponentId comp_id{0};
        uint32_t payload_offset{0};
        uint32_t payload_size{0};
    };

    struct SegmentToken {
        size_t cmd_start{0};
        size_t payload_start{0};
        size_t reserved_start{0};
        bool active{false};
    };

    SegmentToken begin_segment() noexcept;
    void commit_segment(const SegmentToken& token) noexcept;
    void rollback_segment(const SegmentToken& token, EcsWorld& world) noexcept;

    EntityId defer_spawn(EcsWorld& world) noexcept;
    void defer_destroy(EntityId id) noexcept;
    void defer_add_component(EntityId id, ComponentId comp_id, std::span<const std::byte> data) noexcept;
    void defer_remove_component(EntityId id, ComponentId comp_id) noexcept;

    template <TrivialComponent T>
    void defer_add(EntityId id, const T& value) noexcept {
        defer_add_component(id, component_id<T>(), std::as_bytes(std::span{&value, 1}));
    }

    template <TrivialComponent T>
    void defer_remove(EntityId id) noexcept {
        defer_remove_component(id, component_id<T>());
    }

    void flush_sync_point(EcsWorld& world) noexcept;

    size_t pending_command_count() const noexcept { return committed_cmds_.size(); }

private:
    std::vector<Command> staging_cmds_;
    std::vector<std::byte> staging_payloads_;
    std::vector<EntityId> staging_reserved_;

    std::vector<Command> committed_cmds_;
    std::vector<std::byte> committed_payloads_;
};

class EcsWorld {
public:
    explicit EcsWorld(SlabPool* external_slab = nullptr) noexcept;
    ~EcsWorld() noexcept;

    EcsWorld(const EcsWorld&) = delete;
    EcsWorld& operator=(const EcsWorld&) = delete;

    // Immediate Entity Lifecycle
    EntityId spawn() noexcept;
    bool destroy(EntityId id) noexcept;

    // Deferred Spawn Slot Reservation (for CommandQueue)
    EntityId reserve_entity() noexcept;
    void materialize_reserved(EntityId id) noexcept;
    void release_reserved(EntityId id) noexcept;

    // O(1) Handle Validation (target < 5 ns)
    inline bool is_alive(EntityId id) const noexcept {
        if (id.gen == 0 || id.index >= records_.size()) return false;
        const EntityRecord& rec = records_[id.index];
        return rec.alive && rec.generation == id.gen;
    }

    inline bool is_alive_or_reserved(EntityId id) const noexcept {
        if (id.gen == 0 || id.index >= records_.size()) return false;
        const EntityRecord& rec = records_[id.index];
        return (rec.alive || rec.reserved) && rec.generation == id.gen;
    }

    bool is_quarantined(uint32_t index) const noexcept {
        return index < records_.size() && records_[index].quarantined;
    }

    uint16_t slot_generation(uint32_t index) const noexcept {
        return index < records_.size() ? records_[index].generation : 0;
    }

    // Components (Immediate)
    bool add_component_raw(EntityId id, ComponentId comp_id, std::span<const std::byte> data) noexcept;
    bool remove_component_raw(EntityId id, ComponentId comp_id) noexcept;
    const std::byte* try_get_raw(EntityId id, ComponentId comp_id) const noexcept;
    std::byte* try_get_mut_raw(EntityId id, ComponentId comp_id) noexcept;

    template <TrivialComponent T>
    bool add_component(EntityId id, const T& value = T{}) noexcept {
        return add_component_raw(id, component_id<T>(), std::as_bytes(std::span{&value, 1}));
    }

    template <TrivialComponent T>
    bool remove_component(EntityId id) noexcept {
        return remove_component_raw(id, component_id<T>());
    }

    template <TrivialComponent T>
    const T* try_get(EntityId id) const noexcept {
        return reinterpret_cast<const T*>(try_get_raw(id, component_id<T>()));
    }

    template <TrivialComponent T>
    T* try_get_mut(EntityId id) noexcept {
        return reinterpret_cast<T*>(try_get_mut_raw(id, component_id<T>()));
    }

    // Archetype Query Iteration (SoA linear traversal)
    template <TrivialComponent... Ts, typename Fn>
    void each(Fn&& fn) noexcept {
        const std::array<ComponentId, sizeof...(Ts)> req_ids{component_id<Ts>()...};
        for (Archetype& arch : archetypes_) {
            std::array<int32_t, sizeof...(Ts)> col_indices{};
            bool has_all = true;
            for (size_t i = 0; i < sizeof...(Ts); ++i) {
                col_indices[i] = arch.find_column(req_ids[i]);
                if (col_indices[i] < 0) {
                    has_all = false;
                    break;
                }
            }
            if (!has_all) continue;

            for (size_t c = 0; c < arch.chunks.size(); ++c) {
                const uint16_t count = arch.chunk_counts[c];
                if (count == 0) continue;
                EntityId* entities = arch.chunk_entities(c);
                auto ptrs = std::make_tuple(
                    reinterpret_cast<Ts*>(arch.column_ptr(c, col_indices[index_of<Ts, Ts...>()]))...
                );
                for (uint16_t i = 0; i < count; ++i) {
                    fn(entities[i], std::get<Ts*>(ptrs)[i]...);
                }
            }
        }
    }

    size_t alive_count() const noexcept { return alive_count_; }
    size_t quarantined_count() const noexcept { return quarantined_count_; }
    size_t archetype_count() const noexcept { return archetypes_.size(); }

    struct ArchetypeStat {
        std::vector<ComponentId> components;
        size_t entity_count{0};
    };
    std::vector<ArchetypeStat> archetype_stats() const noexcept {
        std::vector<ArchetypeStat> out;
        out.reserve(archetypes_.size());
        for (const Archetype& arch : archetypes_) {
            size_t count = 0;
            for (uint16_t c : arch.chunk_counts) count += c;
            out.push_back(ArchetypeStat{arch.signature.ids, count});
        }
        return out;
    }

    CommandQueue& commands() noexcept { return command_queue_; }
    const CommandQueue& commands() const noexcept { return command_queue_; }

    void flush_commands() noexcept { command_queue_.flush_sync_point(*this); }

    // Clone snapshot (for Play mode rollback in IDE)
    // Snapshot preserves active records & component data.
    size_t total_records() const noexcept { return records_.size(); }

private:
    template <typename Target, typename First, typename... Rest>
    static constexpr size_t index_of() noexcept {
        if constexpr (std::is_same_v<Target, First>) {
            return 0;
        } else {
            return 1 + index_of<Target, Rest...>();
        }
    }

    uint32_t get_or_create_archetype(const ArchetypeSignature& sig) noexcept;
    void insert_into_archetype(uint32_t arch_id, EntityId id) noexcept;
    void swap_remove_from_archetype(EntityRecord& rec) noexcept;

    SlabPool* slab_{nullptr};
    bool owns_slab_{false};
    std::vector<EntityRecord> records_;
    std::vector<uint32_t> free_list_;
    std::vector<Archetype> archetypes_;
    CommandQueue command_queue_;
    size_t alive_count_{0};
    size_t quarantined_count_{0};
};

} // namespace moonlite
