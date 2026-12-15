#include "moonlite/editor/studio_snapshot.hpp"

#include <cstring>

namespace moonlite::editor {

namespace {

constexpr size_t kOffMagic = 0;
constexpr size_t kOffVersion = 4;
constexpr size_t kOffHeaderSize = 6;
constexpr size_t kOffCapacity = 8;
constexpr size_t kOffWrite = 12;
constexpr size_t kOffRead = 16;
constexpr size_t kOffDropped = 20;
constexpr size_t kOffSeq = 24;

template <typename T>
T load_le(const uint8_t* p) noexcept {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

template <typename T>
void store_le(uint8_t* p, T v) noexcept {
    std::memcpy(p, &v, sizeof(T));
}

uint32_t align8(uint32_t v) noexcept { return (v + 7u) & ~7u; }

} // namespace

bool SnapshotRingWriter::initialize(std::span<uint8_t> buffer) noexcept {
    if (buffer.size() < kSnapshotRingHeaderSize + 16) return false;
    uint8_t* p = buffer.data();
    std::memset(p, 0, kSnapshotRingHeaderSize);
    const uint32_t capacity = static_cast<uint32_t>(buffer.size());
    store_le<uint32_t>(p + kOffMagic, kSnapshotRingMagic);
    store_le<uint16_t>(p + kOffVersion, kSnapshotRingVersion);
    store_le<uint16_t>(p + kOffHeaderSize, kSnapshotRingHeaderSize);
    store_le<uint32_t>(p + kOffCapacity, capacity);
    store_le<uint32_t>(p + kOffWrite, 0);
    store_le<uint32_t>(p + kOffRead, 0);
    store_le<uint32_t>(p + kOffDropped, 0);
    store_le<uint64_t>(p + kOffSeq, 0);
    return true;
}

SnapshotRingWriter::SnapshotRingWriter(std::span<uint8_t> buffer) noexcept : buffer_(buffer) {
    if (buffer_.size() < kSnapshotRingHeaderSize + 16) return;
    uint8_t* p = buffer_.data();
    if (load_le<uint32_t>(p + kOffMagic) != kSnapshotRingMagic ||
        load_le<uint16_t>(p + kOffVersion) != kSnapshotRingVersion) {
        return;
    }
    const uint32_t capacity = load_le<uint32_t>(p + kOffCapacity);
    if (capacity != buffer_.size() || capacity <= kSnapshotRingHeaderSize) return;
    uint32_t data_cap = capacity - kSnapshotRingHeaderSize;
    data_cap &= ~7u; // keep data region 8-byte aligned
    if (data_cap < 16) return;
    data_capacity_ = data_cap;
    dropped_ = load_le<uint32_t>(p + kOffDropped);
    valid_ = true;
}

bool SnapshotRingWriter::write_record(SnapshotRecordType type, std::string_view payload) noexcept {
    if (!valid_) return false;
    const uint32_t raw_size = 8u + static_cast<uint32_t>(payload.size());
    if (raw_size > data_capacity_) {
        ++dropped_;
        return false;
    }
    const uint32_t total = align8(raw_size);
    if (total > data_capacity_) {
        ++dropped_;
        return false;
    }

    uint8_t* hdr = buffer_.data();
    uint32_t write_pos = load_le<uint32_t>(hdr + kOffWrite);
    uint32_t read_pos = load_le<uint32_t>(hdr + kOffRead);

    // If the record would straddle the end of the data region, we must also reserve
    // space for the padding record at the tail before checking free capacity.
    const uint32_t cursor = write_pos % data_capacity_;
    const bool needs_padding = cursor + total > data_capacity_;
    const uint32_t pad = needs_padding ? (data_capacity_ - cursor) : 0u;
    const uint32_t required = pad + total;

    // Make room by dropping oldest whole records if the ring is full.
    while (write_pos - read_pos + required > data_capacity_ && read_pos < write_pos) {
        const uint32_t off = kSnapshotRingHeaderSize + (read_pos % data_capacity_);
        if (off + 8u > buffer_.size()) {
            read_pos = write_pos;
            break;
        }
        const uint16_t rec_type = load_le<uint16_t>(hdr + off);
        const uint32_t rec_len = load_le<uint32_t>(hdr + off + 4u);
        const uint64_t rec_total64 = align8(8u + static_cast<uint64_t>(rec_len));
        if (rec_total64 > data_capacity_ || rec_type > static_cast<uint16_t>(SnapshotRecordType::SceneRevision)) {
            read_pos = write_pos;
            break;
        }
        read_pos += static_cast<uint32_t>(rec_total64);
        ++dropped_;
    }
    if (write_pos - read_pos + required > data_capacity_) {
        ++dropped_;
        return false;
    }

    uint32_t out_cursor = cursor;
    if (needs_padding) {
        // pad is a multiple of 8 because cursor and data_capacity_ are both 8-aligned.
        const uint32_t pad_off = kSnapshotRingHeaderSize + cursor;
        store_le<uint16_t>(hdr + pad_off, static_cast<uint16_t>(SnapshotRecordType::Padding));
        store_le<uint16_t>(hdr + pad_off + 2u, 0u);
        store_le<uint32_t>(hdr + pad_off + 4u, pad - 8u);
        write_pos += pad;
        out_cursor = 0;
    }

    const uint32_t off = kSnapshotRingHeaderSize + out_cursor;
    store_le<uint16_t>(hdr + off, static_cast<uint16_t>(type));
    store_le<uint16_t>(hdr + off + 2u, 0u);
    store_le<uint32_t>(hdr + off + 4u, static_cast<uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(hdr + off + 8u, payload.data(), payload.size());
    }
    if (total > raw_size) {
        std::memset(hdr + off + 8u + payload.size(), 0, total - raw_size);
    }
    write_pos += total;

    store_le<uint32_t>(hdr + kOffWrite, write_pos);
    store_le<uint32_t>(hdr + kOffRead, read_pos);
    store_le<uint32_t>(hdr + kOffDropped, dropped_);
    store_le<uint64_t>(hdr + kOffSeq, load_le<uint64_t>(hdr + kOffSeq) + 1u);
    ++records_;
    return true;
}

std::vector<SnapshotRecordView> read_snapshot_records(std::span<uint8_t> buffer, bool advance) noexcept {
    std::vector<SnapshotRecordView> out;
    if (buffer.size() < kSnapshotRingHeaderSize + 16) return out;
    uint8_t* hdr = buffer.data();
    if (load_le<uint32_t>(hdr + kOffMagic) != kSnapshotRingMagic ||
        load_le<uint16_t>(hdr + kOffVersion) != kSnapshotRingVersion) {
        return out;
    }
    const uint32_t capacity = load_le<uint32_t>(hdr + kOffCapacity);
    if (capacity != buffer.size() || capacity <= kSnapshotRingHeaderSize) return out;
    uint32_t data_cap = (capacity - kSnapshotRingHeaderSize) & ~7u;
    if (data_cap < 16) return out;

    uint32_t write_pos = load_le<uint32_t>(hdr + kOffWrite);
    uint32_t read_pos = load_le<uint32_t>(hdr + kOffRead);
    while (read_pos < write_pos) {
        const uint32_t cursor = read_pos % data_cap;
        if (cursor + 8u > data_cap) {
            read_pos += data_cap - cursor;
            continue;
        }
        const uint32_t off = kSnapshotRingHeaderSize + cursor;
        const uint16_t type = load_le<uint16_t>(hdr + off);
        const uint16_t flags = load_le<uint16_t>(hdr + off + 2u);
        const uint32_t len = load_le<uint32_t>(hdr + off + 4u);
        const uint64_t total64 = align8(8u + static_cast<uint64_t>(len));
        if (total64 > data_cap || read_pos + total64 > write_pos ||
            off + 8u + static_cast<size_t>(len) > buffer.size()) {
            break;
        }
        if (type != static_cast<uint16_t>(SnapshotRecordType::Padding) &&
            type <= static_cast<uint16_t>(SnapshotRecordType::SceneRevision)) {
            SnapshotRecordView rec;
            rec.type = static_cast<SnapshotRecordType>(type);
            rec.flags = flags;
            rec.payload.assign(buffer.begin() + off + 8u, buffer.begin() + off + 8u + len);
            out.push_back(std::move(rec));
        }
        read_pos += static_cast<uint32_t>(total64);
    }
    if (advance) store_le<uint32_t>(hdr + kOffRead, read_pos);
    return out;
}

} // namespace moonlite::editor
