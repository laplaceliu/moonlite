#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <vector>

namespace moonlite {

struct MemoryStats {
    size_t persistent_bytes{0};
    size_t arena_used_bytes{0};
    size_t arena_capacity_bytes{0};
    size_t frame_used_bytes{0};
    size_t frame_capacity_bytes{0};
    size_t slab_active_chunks{0};
    size_t slab_total_chunks{0};
};

// Level 1: Persistent Heap (engine global lifetime, tracked)
class PersistentAllocator {
public:
    void* allocate(size_t bytes, size_t alignment = alignof(std::max_align_t)) noexcept;
    void* reallocate(void* ptr, size_t old_bytes, size_t new_bytes, size_t alignment = alignof(std::max_align_t)) noexcept;
    void deallocate(void* ptr, size_t bytes, size_t alignment = alignof(std::max_align_t)) noexcept;

    size_t live_bytes() const noexcept { return live_bytes_.load(std::memory_order_relaxed); }

private:
    std::atomic<size_t> live_bytes_{0};
};

// Level 2: Level Arena (bulk reset on scene load/unload)
class ArenaAllocator {
public:
    explicit ArenaAllocator(size_t capacity_bytes = 4 * 1024 * 1024) noexcept;
    ~ArenaAllocator() noexcept;

    ArenaAllocator(const ArenaAllocator&) = delete;
    ArenaAllocator& operator=(const ArenaAllocator&) = delete;
    ArenaAllocator(ArenaAllocator&&) noexcept;
    ArenaAllocator& operator=(ArenaAllocator&&) noexcept;

    void* allocate(size_t bytes, size_t alignment = 16) noexcept;
    void reset() noexcept { offset_ = 0; }

    size_t used_bytes() const noexcept { return offset_; }
    size_t capacity_bytes() const noexcept { return capacity_; }

private:
    std::byte* buffer_{nullptr};
    size_t capacity_{0};
    size_t offset_{0};
};

// Level 3: Frame Linear Allocator (reset every frame; zero malloc/free in main loop)
class FrameAllocator {
public:
    explicit FrameAllocator(size_t capacity_bytes = 2 * 1024 * 1024) noexcept;
    ~FrameAllocator() noexcept;

    FrameAllocator(const FrameAllocator&) = delete;
    FrameAllocator& operator=(const FrameAllocator&) = delete;

    void* allocate(size_t bytes, size_t alignment = 64) noexcept;

    template <typename T>
    T* alloc_array(size_t count) noexcept {
        if (count == 0) return nullptr;
        void* p = allocate(sizeof(T) * count, alignof(T) > 16 ? alignof(T) : 16);
        return static_cast<T*>(p);
    }

    void reset() noexcept { offset_ = 0; }
    size_t used_bytes() const noexcept { return offset_; }
    size_t capacity_bytes() const noexcept { return capacity_; }

private:
    std::byte* buffer_{nullptr};
    size_t capacity_{0};
    size_t offset_{0};
};

// Level 4: Pool/Slab (16 KB chunks, 64-byte aligned for ECS Archetypes & GPU wrappers)
class SlabPool {
public:
    static constexpr size_t kChunkSize = 16 * 1024;
    static constexpr size_t kChunkAlignment = 64;

    explicit SlabPool(size_t initial_chunks = 16) noexcept;
    ~SlabPool() noexcept;

    SlabPool(const SlabPool&) = delete;
    SlabPool& operator=(const SlabPool&) = delete;

    void* acquire_chunk() noexcept;
    void release_chunk(void* chunk) noexcept;

    size_t active_chunks() const noexcept { return active_chunks_; }
    size_t total_chunks() const noexcept { return blocks_.size(); }

private:
    std::vector<std::byte*> blocks_;
    std::vector<void*> free_list_;
    size_t active_chunks_{0};
};

// Unified 4-tier Memory Subsystem
class MemorySubsystem {
public:
    MemorySubsystem(size_t level_arena_bytes = 4 * 1024 * 1024,
                    size_t frame_bytes = 2 * 1024 * 1024,
                    size_t initial_slabs = 32) noexcept
        : level_arena_(level_arena_bytes), frame_(frame_bytes), slab_(initial_slabs) {}

    PersistentAllocator& persistent() noexcept { return persistent_; }
    ArenaAllocator& level_arena() noexcept { return level_arena_; }
    FrameAllocator& frame() noexcept { return frame_; }
    SlabPool& slab() noexcept { return slab_; }

    MemoryStats stats() const noexcept {
        return {
            persistent_.live_bytes(),
            level_arena_.used_bytes(),
            level_arena_.capacity_bytes(),
            frame_.used_bytes(),
            frame_.capacity_bytes(),
            slab_.active_chunks(),
            slab_.total_chunks(),
        };
    }

private:
    PersistentAllocator persistent_;
    ArenaAllocator level_arena_;
    FrameAllocator frame_;
    SlabPool slab_;
};

} // namespace moonlite
