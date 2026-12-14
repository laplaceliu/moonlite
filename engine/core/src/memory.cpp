#include "moonlite/core/memory.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace moonlite {

namespace {
size_t align_up(size_t value, size_t alignment) noexcept {
    const size_t mask = alignment - 1;
    return (value + mask) & ~mask;
}

void* aligned_alloc_compat(size_t alignment, size_t size) noexcept {
    const size_t safe_align = std::max(alignment, sizeof(void*));
    const size_t safe_size = align_up(std::max<size_t>(size, safe_align), safe_align);
#if defined(_WIN32)
    return _aligned_malloc(safe_size, safe_align);
#else
    void* ptr = nullptr;
    if (posix_memalign(&ptr, safe_align, safe_size) != 0) {
        return nullptr;
    }
    return ptr;
#endif
}

void aligned_free_compat(void* ptr) noexcept {
    if (!ptr) return;
#if defined(_WIN32)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}
} // namespace

void* PersistentAllocator::allocate(size_t bytes, size_t alignment) noexcept {
    if (bytes == 0) bytes = 1;
    void* ptr = aligned_alloc_compat(alignment, bytes);
    if (ptr) {
        live_bytes_.fetch_add(bytes, std::memory_order_relaxed);
    }
    return ptr;
}

void* PersistentAllocator::reallocate(void* ptr, size_t old_bytes, size_t new_bytes, size_t alignment) noexcept {
    if (new_bytes == 0) {
        deallocate(ptr, old_bytes, alignment);
        return nullptr;
    }
    void* next = allocate(new_bytes, alignment);
    if (!next) return nullptr;
    if (ptr && old_bytes > 0) {
        std::memcpy(next, ptr, std::min(old_bytes, new_bytes));
        deallocate(ptr, old_bytes, alignment);
    }
    return next;
}

void PersistentAllocator::deallocate(void* ptr, size_t bytes, size_t /*alignment*/) noexcept {
    if (!ptr) return;
    aligned_free_compat(ptr);
    live_bytes_.fetch_sub(bytes, std::memory_order_relaxed);
}

ArenaAllocator::ArenaAllocator(size_t capacity_bytes) noexcept
    : capacity_(capacity_bytes) {
    if (capacity_ > 0) {
        buffer_ = static_cast<std::byte*>(aligned_alloc_compat(64, capacity_));
        if (!buffer_) capacity_ = 0;
    }
}

ArenaAllocator::~ArenaAllocator() noexcept {
    aligned_free_compat(buffer_);
}

ArenaAllocator::ArenaAllocator(ArenaAllocator&& other) noexcept
    : buffer_(other.buffer_), capacity_(other.capacity_), offset_(other.offset_) {
    other.buffer_ = nullptr;
    other.capacity_ = 0;
    other.offset_ = 0;
}

ArenaAllocator& ArenaAllocator::operator=(ArenaAllocator&& other) noexcept {
    if (this != &other) {
        aligned_free_compat(buffer_);
        buffer_ = other.buffer_;
        capacity_ = other.capacity_;
        offset_ = other.offset_;
        other.buffer_ = nullptr;
        other.capacity_ = 0;
        other.offset_ = 0;
    }
    return *this;
}

void* ArenaAllocator::allocate(size_t bytes, size_t alignment) noexcept {
    if (!buffer_ || bytes == 0) return nullptr;
    const size_t aligned_off = align_up(offset_, alignment);
    if (aligned_off > capacity_ || bytes > capacity_ - aligned_off) {
        return nullptr;
    }
    offset_ = aligned_off + bytes;
    return buffer_ + aligned_off;
}

FrameAllocator::FrameAllocator(size_t capacity_bytes) noexcept
    : capacity_(capacity_bytes) {
    if (capacity_ > 0) {
        buffer_ = static_cast<std::byte*>(aligned_alloc_compat(64, capacity_));
        if (!buffer_) capacity_ = 0;
    }
}

FrameAllocator::~FrameAllocator() noexcept {
    aligned_free_compat(buffer_);
}

void* FrameAllocator::allocate(size_t bytes, size_t alignment) noexcept {
    if (!buffer_ || bytes == 0) return nullptr;
    const size_t aligned_off = align_up(offset_, alignment);
    if (aligned_off > capacity_ || bytes > capacity_ - aligned_off) {
        return nullptr;
    }
    offset_ = aligned_off + bytes;
    return buffer_ + aligned_off;
}

SlabPool::SlabPool(size_t initial_chunks) noexcept {
    blocks_.reserve(initial_chunks);
    free_list_.reserve(initial_chunks);
    for (size_t i = 0; i < initial_chunks; ++i) {
        auto* mem = static_cast<std::byte*>(aligned_alloc_compat(kChunkAlignment, kChunkSize));
        if (mem) {
            blocks_.push_back(mem);
            free_list_.push_back(mem);
        }
    }
}

SlabPool::~SlabPool() noexcept {
    for (std::byte* blk : blocks_) {
        aligned_free_compat(blk);
    }
}

void* SlabPool::acquire_chunk() noexcept {
    if (free_list_.empty()) {
        auto* mem = static_cast<std::byte*>(aligned_alloc_compat(kChunkAlignment, kChunkSize));
        if (!mem) return nullptr;
        blocks_.push_back(mem);
        ++active_chunks_;
        return mem;
    }
    void* chunk = free_list_.back();
    free_list_.pop_back();
    ++active_chunks_;
    return chunk;
}

void SlabPool::release_chunk(void* chunk) noexcept {
    if (!chunk) return;
    free_list_.push_back(chunk);
    if (active_chunks_ > 0) {
        --active_chunks_;
    }
}

} // namespace moonlite
