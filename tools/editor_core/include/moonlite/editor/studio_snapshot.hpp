#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::editor {

inline constexpr uint32_t kSnapshotRingMagic = 0x42534C4Du; // "MLSB" LE
inline constexpr uint16_t kSnapshotRingVersion = 1;
inline constexpr uint16_t kSnapshotRingHeaderSize = 64;

enum class SnapshotRecordType : uint16_t {
    Padding = 0,
    EntitySnapshot = 1,
    SelectionSnapshot = 2,
    ProfilerFrame = 3,
    DebugEvent = 4,
    SceneRevision = 5,
};

// Fixed header layout (little-endian, 64 bytes):
//   u32 magic, u16 version, u16 header_size, u32 capacity,
//   u32 write_offset, u32 read_offset, u32 dropped, u64 seq, u8 reserved[32].
// Records are 8-byte header (u16 type, u16 flags, u32 length) + payload, padded to 8 bytes.
class SnapshotRingWriter {
public:
    explicit SnapshotRingWriter(std::span<uint8_t> buffer) noexcept;

    static bool initialize(std::span<uint8_t> buffer) noexcept;
    bool valid() const noexcept { return valid_; }
    bool write_record(SnapshotRecordType type, std::string_view payload) noexcept;
    uint32_t dropped() const noexcept { return dropped_; }
    uint32_t record_count() const noexcept { return records_; }

private:
    std::span<uint8_t> buffer_;
    uint32_t data_capacity_{0};
    bool valid_{false};
    uint32_t dropped_{0};
    uint32_t records_{0};
};

struct SnapshotRecordView {
    SnapshotRecordType type{SnapshotRecordType::Padding};
    uint16_t flags{0};
    std::vector<uint8_t> payload;
};

// Test/consumer helper: reads all unread records from the ring. When advance is true the
// header read_offset is advanced so a subsequent read sees only newer records.
std::vector<SnapshotRecordView> read_snapshot_records(std::span<uint8_t> buffer, bool advance) noexcept;

struct StudioSnapshot {
    std::string entities_json{"{\"entities\":[]}"};
    std::string selection_json{"{\"selected\":[]}"};
    std::string profiler_json{"{}"};
};

} // namespace moonlite::editor
