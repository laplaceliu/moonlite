#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/core/task_graph.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite {

enum class ChunkPriority : uint8_t {
    Essential = 0,
    Streaming = 1,
    Bytecode = 2,
    Metadata = 3,
};

enum class ChunkCompression : uint8_t {
    None = 0,
    Zstd = 1,
};

enum class CapabilityFlag : uint64_t {
    None = 0,
    CloudSave = 1ULL << 0,
    Leaderboard = 1ULL << 1,
    IAP = 1ULL << 2,
    Multiplayer = 1ULL << 3,
    ModSupport = 1ULL << 4,
};

struct BootManifest {
    uint16_t engine_major{0};
    uint16_t engine_minor{1};
    uint32_t api_version{1};
    uint32_t bytecode_version{6};
    uint64_t capabilities_mask{0};
    std::string entry_module{"main"};
    std::string title{"MoonLite Game"};
};

struct GpakChunkEntry {
    uint64_t asset_id{0};
    uint64_t path_hash{0};
    ChunkPriority priority{ChunkPriority::Essential};
    ChunkCompression compression{ChunkCompression::None};
    std::string path;
    uint64_t offset{0};
    uint64_t size{0};
    uint64_t uncompressed_size{0};
    Hash256 content_hash{};
};

struct GpakInputChunk {
    std::string path;
    ChunkPriority priority{ChunkPriority::Essential};
    std::vector<std::byte> data;
};

struct GpakBuildInput {
    BootManifest manifest;
    std::vector<GpakInputChunk> chunks;
    bool enable_zstd{true};
};

class GpakPackage {
public:
    static constexpr uint32_t kMagic = 0x4B41504Du; // "MPAK" LE
    static constexpr uint32_t kFormatVersion = 1;

    static Result<std::vector<std::byte>> pack(const GpakBuildInput& input) noexcept;
    static Result<GpakPackage> open_from_memory(std::vector<std::byte> bytes) noexcept;
    static Result<GpakPackage> open_from_file(std::string_view file_path) noexcept;

    const BootManifest& manifest() const noexcept { return manifest_; }
    const std::vector<GpakChunkEntry>& entries() const noexcept { return entries_; }

    const GpakChunkEntry* find_entry(std::string_view path) const noexcept;
    Result<std::span<const std::byte>> read_chunk(std::string_view path, bool verify_hash = true) const noexcept;
    Result<std::vector<std::byte>> read_chunk_decoded(std::string_view path, bool verify_hash = true) const noexcept;
    VoidResult verify_all() const noexcept;

    bool is_engine_compatible(uint16_t runtime_major, uint16_t runtime_minor,
                              uint32_t min_bytecode_ver, uint32_t max_bytecode_ver) const noexcept;

    static Result<std::vector<std::byte>> decode_chunk_bytes(const GpakChunkEntry& entry,
                                                             std::span<const std::byte> raw_slice,
                                                             bool verify_hash = true) noexcept;

private:
    BootManifest manifest_;
    std::vector<GpakChunkEntry> entries_;
    std::vector<std::byte> blob_;
};

// Streaming Range / Essential-First reader for .gpak packages (engine_design.md §6)
// Parses only header + chunk index first, then fetches Essential or Streaming chunks by byte range.
class GpakStreamSession {
public:
    using RangeFetchFn = std::function<Result<std::vector<std::byte>>(uint64_t offset, uint64_t size)>;

    static Result<GpakStreamSession> open_file(std::string_view file_path) noexcept;
    static Result<GpakStreamSession> open_range(uint64_t total_size, RangeFetchFn fetcher) noexcept;

    VoidResult fetch_essential() noexcept;
    TaskId request_chunk_async(TaskGraph& tg, std::string_view path) noexcept;
    bool is_chunk_cached(std::string_view path) const noexcept;
    Result<std::vector<std::byte>> read_chunk_decoded(std::string_view path) noexcept;

    const BootManifest& manifest() const noexcept { return manifest_; }
    const std::vector<GpakChunkEntry>& entries() const noexcept { return entries_; }
    uint64_t bytes_streamed() const noexcept { return bytes_streamed_; }

private:
    BootManifest manifest_{};
    std::vector<GpakChunkEntry> entries_;
    RangeFetchFn fetcher_;
    std::unordered_map<std::string, std::vector<std::byte>> fetched_chunks_;
    uint64_t bytes_streamed_{0};
};

} // namespace moonlite
