#include "moonlite/vfs/gpak.hpp"

#include <cstdio>
#include <cstring>

namespace moonlite {

namespace {

void write_u8(std::vector<std::byte>& out, uint8_t v) noexcept {
    out.push_back(static_cast<std::byte>(v));
}

void write_u16(std::vector<std::byte>& out, uint16_t v) noexcept {
    for (int i = 0; i < 2; ++i) out.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFF));
}

void write_u32(std::vector<std::byte>& out, uint32_t v) noexcept {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFF));
}

void write_u64(std::vector<std::byte>& out, uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFF));
}

void write_str(std::vector<std::byte>& out, std::string_view s) noexcept {
    write_u16(out, static_cast<uint16_t>(s.size()));
    const auto bytes = std::as_bytes(std::span{s.data(), s.size()});
    out.insert(out.end(), bytes.begin(), bytes.end());
}

struct Cursor {
    std::span<const std::byte> data;
    size_t pos{0};

    bool has(size_t n) const noexcept { return pos <= data.size() && n <= data.size() - pos; }

    bool read_u8(uint8_t& out) noexcept {
        if (!has(1)) return false;
        out = static_cast<uint8_t>(data[pos++]);
        return true;
    }
    bool read_u16(uint16_t& out) noexcept {
        if (!has(2)) return false;
        out = static_cast<uint16_t>(uint8_t(data[pos])) |
              (static_cast<uint16_t>(uint8_t(data[pos + 1])) << 8);
        pos += 2;
        return true;
    }
    bool read_u32(uint32_t& out) noexcept {
        if (!has(4)) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) out |= uint32_t(uint8_t(data[pos + i])) << (i * 8);
        pos += 4;
        return true;
    }
    bool read_u64(uint64_t& out) noexcept {
        if (!has(8)) return false;
        out = 0;
        for (int i = 0; i < 8; ++i) out |= uint64_t(uint8_t(data[pos + i])) << (i * 8);
        pos += 8;
        return true;
    }
    bool read_str(std::string& out) noexcept {
        uint16_t len = 0;
        if (!read_u16(len) || !has(len)) return false;
        out.assign(reinterpret_cast<const char*>(data.data() + pos), len);
        pos += len;
        return true;
    }
    bool read_hash(Hash256& out) noexcept {
        if (!has(out.size())) return false;
        std::memcpy(out.data(), data.data() + pos, out.size());
        pos += out.size();
        return true;
    }
};

} // namespace

Result<std::vector<std::byte>> GpakPackage::pack(const GpakBuildInput& input) noexcept {
    std::vector<std::byte> header;
    header.reserve(4096);

    // Magic + FormatVersion + Flags
    write_u32(header, kMagic);
    write_u32(header, kFormatVersion);
    write_u32(header, 0); // flags

    // Boot Manifest
    write_u16(header, input.manifest.engine_major);
    write_u16(header, input.manifest.engine_minor);
    write_u32(header, input.manifest.api_version);
    write_u32(header, input.manifest.bytecode_version);
    write_u64(header, input.manifest.capabilities_mask);
    write_str(header, input.manifest.entry_module);
    write_str(header, input.manifest.title);

    // Reserve space to patch chunk offsets after computing index table size
    const uint32_t chunk_count = static_cast<uint32_t>(input.chunks.size());
    write_u32(header, chunk_count);

    // Precompute index entry size
    std::vector<GpakChunkEntry> entries;
    entries.reserve(chunk_count);
    size_t index_bytes = 0;
    for (uint32_t i = 0; i < chunk_count; ++i) {
        const auto& c = input.chunks[i];
        GpakChunkEntry e;
        e.asset_id = static_cast<uint64_t>(i + 1);
        e.path_hash = fnv1a_64(c.path);
        e.priority = c.priority;
        e.compression = ChunkCompression::None;
        e.path = c.path;
        e.size = c.data.size();
        e.uncompressed_size = c.data.size();
        e.content_hash = blake3_256(std::span<const std::byte>(c.data));
        entries.push_back(e);

        index_bytes += 8 + 8 + 1 + 1 + 2 + e.path.size() + 8 + 8 + 8 + 32;
    }

    uint64_t data_cursor = header.size() + index_bytes;
    for (auto& e : entries) {
        e.offset = data_cursor;
        data_cursor += e.size;

        write_u64(header, e.asset_id);
        write_u64(header, e.path_hash);
        write_u8(header, static_cast<uint8_t>(e.priority));
        write_u8(header, static_cast<uint8_t>(e.compression));
        write_str(header, e.path);
        write_u64(header, e.offset);
        write_u64(header, e.size);
        write_u64(header, e.uncompressed_size);
        const auto hbytes = std::as_bytes(std::span{e.content_hash});
        header.insert(header.end(), hbytes.begin(), hbytes.end());
    }

    // Append payload blobs
    header.reserve(static_cast<size_t>(data_cursor));
    for (const auto& c : input.chunks) {
        header.insert(header.end(), c.data.begin(), c.data.end());
    }

    return header;
}

Result<GpakPackage> GpakPackage::open_from_memory(std::vector<std::byte> bytes) noexcept {
    Cursor cur{std::span<const std::byte>(bytes), 0};
    uint32_t magic = 0, version = 0, flags = 0;
    if (!cur.read_u32(magic) || !cur.read_u32(version) || !cur.read_u32(flags)) {
        return make_error(ErrorCode::InvalidFormat, "gpak header truncated");
    }
    if (magic != kMagic) {
        return make_error(ErrorCode::InvalidFormat, "invalid gpak magic");
    }
    if (version != kFormatVersion) {
        return make_error(ErrorCode::UnsupportedVersion, "unsupported gpak version");
    }

    GpakPackage pkg;
    if (!cur.read_u16(pkg.manifest_.engine_major) ||
        !cur.read_u16(pkg.manifest_.engine_minor) ||
        !cur.read_u32(pkg.manifest_.api_version) ||
        !cur.read_u32(pkg.manifest_.bytecode_version) ||
        !cur.read_u64(pkg.manifest_.capabilities_mask) ||
        !cur.read_str(pkg.manifest_.entry_module) ||
        !cur.read_str(pkg.manifest_.title)) {
        return make_error(ErrorCode::InvalidFormat, "gpak manifest truncated");
    }

    uint32_t chunk_count = 0;
    if (!cur.read_u32(chunk_count)) {
        return make_error(ErrorCode::InvalidFormat, "gpak chunk count missing");
    }

    pkg.entries_.reserve(chunk_count);
    for (uint32_t i = 0; i < chunk_count; ++i) {
        GpakChunkEntry e;
        uint8_t prio = 0, comp = 0;
        if (!cur.read_u64(e.asset_id) ||
            !cur.read_u64(e.path_hash) ||
            !cur.read_u8(prio) ||
            !cur.read_u8(comp) ||
            !cur.read_str(e.path) ||
            !cur.read_u64(e.offset) ||
            !cur.read_u64(e.size) ||
            !cur.read_u64(e.uncompressed_size) ||
            !cur.read_hash(e.content_hash)) {
            return make_error(ErrorCode::InvalidFormat, "gpak chunk index truncated");
        }
        e.priority = static_cast<ChunkPriority>(prio);
        e.compression = static_cast<ChunkCompression>(comp);
        if (e.offset > bytes.size() || e.size > bytes.size() - e.offset) {
            return make_error(ErrorCode::OutOfBounds, "gpak chunk offset out of bounds");
        }
        pkg.entries_.push_back(std::move(e));
    }

    pkg.blob_ = std::move(bytes);
    return pkg;
}

Result<GpakPackage> GpakPackage::open_from_file(std::string_view file_path) noexcept {
    std::string path_str(file_path);
    std::FILE* f = std::fopen(path_str.c_str(), "rb");
    if (!f) {
        return make_error(ErrorCode::IoError, "failed to open .gpak file");
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "fseek failed");
    }
    const long sz = std::ftell(f);
    if (sz < 0) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "ftell failed");
    }
    std::rewind(f);
    std::vector<std::byte> buf(static_cast<size_t>(sz));
    if (sz > 0 && std::fread(buf.data(), 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "fread failed");
    }
    std::fclose(f);
    return open_from_memory(std::move(buf));
}

const GpakChunkEntry* GpakPackage::find_entry(std::string_view path) const noexcept {
    const uint64_t h = fnv1a_64(path);
    for (const auto& e : entries_) {
        if (e.path_hash == h && e.path == path) {
            return &e;
        }
    }
    return nullptr;
}

Result<std::span<const std::byte>> GpakPackage::read_chunk(std::string_view path, bool verify_hash) const noexcept {
    const GpakChunkEntry* e = find_entry(path);
    if (!e) {
        return make_error(ErrorCode::NotFound, "gpak chunk not found");
    }
    const std::span<const std::byte> slice(blob_.data() + e->offset, static_cast<size_t>(e->size));
    if (verify_hash) {
        const Hash256 actual = blake3_256(slice);
        if (actual != e->content_hash) {
            return make_error(ErrorCode::InvalidFormat, "gpak chunk blake3 mismatch");
        }
    }
    return slice;
}

VoidResult GpakPackage::verify_all() const noexcept {
    for (const auto& e : entries_) {
        const std::span<const std::byte> slice(blob_.data() + e.offset, static_cast<size_t>(e.size));
        if (blake3_256(slice) != e.content_hash) {
            return make_error(ErrorCode::InvalidFormat, "gpak chunk integrity check failed");
        }
    }
    return {};
}

bool GpakPackage::is_engine_compatible(uint16_t runtime_major, uint16_t runtime_minor,
                                       uint32_t min_bytecode_ver, uint32_t max_bytecode_ver) const noexcept {
    if (manifest_.engine_major != runtime_major) return false;
    if (manifest_.engine_minor > runtime_minor) return false;
    if (manifest_.bytecode_version < min_bytecode_ver || manifest_.bytecode_version > max_bytecode_ver) return false;
    return true;
}

} // namespace moonlite
