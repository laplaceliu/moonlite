#include "moonlite/vfs/gpak.hpp"
#include "moonlite/vfs/http_range.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#if MOONLITE_HAS_ZSTD
#include <zstd.h>
#endif

namespace moonlite {

namespace {

bool find_json_member_pos(std::string_view json, std::string_view key, size_t& out_pos) {
    size_t search = 0;
    while (search < json.size()) {
        const size_t p = json.find('"', search);
        if (p == std::string_view::npos) return false;
        const size_t q = json.find('"', p + 1);
        if (q == std::string_view::npos) return false;
        if (json.substr(p + 1, q - p - 1) == key) {
            size_t v = q + 1;
            while (v < json.size() && (json[v] == ' ' || json[v] == '\t' || json[v] == '\r' || json[v] == '\n')) ++v;
            if (v < json.size() && json[v] == ':') {
                ++v;
                while (v < json.size() && (json[v] == ' ' || json[v] == '\t' || json[v] == '\r' || json[v] == '\n')) ++v;
                out_pos = v;
                return true;
            }
        }
        search = q + 1;
    }
    return false;
}

bool parse_json_string_at(std::string_view json, size_t pos, std::string& out) {
    if (pos >= json.size() || json[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < json.size()) {
        const char c = json[pos++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (pos >= json.size()) return false;
        const char e = json[pos++];
        switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(e); break;
        }
    }
    return false;
}

bool parse_json_u64_at(std::string_view json, size_t pos, uint64_t& out) {
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (pos >= json.size() || json[pos] < '0' || json[pos] > '9') return false;
    uint64_t value = 0;
    while (pos < json.size() && json[pos] >= '0' && json[pos] <= '9') {
        value = value * 10u + static_cast<uint64_t>(json[pos++] - '0');
    }
    out = value;
    return true;
}

bool parse_hex_hash(std::string_view hex, Hash256& out) {
    if (hex.size() != out.size() * 2u) return false;
    for (size_t i = 0; i < out.size(); ++i) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int hi = nibble(hex[i * 2u]);
        const int lo = nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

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

VoidResult parse_header_and_index(std::span<const std::byte> bytes,
                                  uint64_t total_pkg_size,
                                  BootManifest& out_manifest,
                                  std::vector<GpakChunkEntry>& out_entries) noexcept {
    Cursor cur{bytes, 0};
    uint32_t magic = 0, version = 0, flags = 0;
    if (!cur.read_u32(magic) || !cur.read_u32(version) || !cur.read_u32(flags)) {
        return make_error(ErrorCode::InvalidFormat, "gpak header truncated");
    }
    if (magic != GpakPackage::kMagic) {
        return make_error(ErrorCode::InvalidFormat, "invalid gpak magic");
    }
    if (version != GpakPackage::kFormatVersion) {
        return make_error(ErrorCode::UnsupportedVersion, "unsupported gpak version");
    }

    if (!cur.read_u16(out_manifest.engine_major) ||
        !cur.read_u16(out_manifest.engine_minor) ||
        !cur.read_u32(out_manifest.api_version) ||
        !cur.read_u32(out_manifest.bytecode_version) ||
        !cur.read_u64(out_manifest.capabilities_mask) ||
        !cur.read_str(out_manifest.entry_module) ||
        !cur.read_str(out_manifest.title)) {
        return make_error(ErrorCode::InvalidFormat, "gpak manifest truncated");
    }

    uint32_t chunk_count = 0;
    if (!cur.read_u32(chunk_count)) {
        return make_error(ErrorCode::InvalidFormat, "gpak chunk count missing");
    }

    out_entries.clear();
    out_entries.reserve(chunk_count);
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
        if (e.offset > total_pkg_size || e.size > total_pkg_size - e.offset) {
            return make_error(ErrorCode::OutOfBounds, "gpak chunk offset out of bounds");
        }
        out_entries.push_back(std::move(e));
    }
    return {};
}

} // namespace

Result<GpakPublishManifest> GpakPublishManifest::parse_json(std::string_view json) noexcept {
    GpakPublishManifest out;
    size_t pos = 0;
    if (find_json_member_pos(json, "size", pos)) (void)parse_json_u64_at(json, pos, out.total_size);
    if (find_json_member_pos(json, "gpak", pos)) (void)parse_json_string_at(json, pos, out.gpak);
    if (find_json_member_pos(json, "integrity", pos)) (void)parse_json_string_at(json, pos, out.integrity);
    if (find_json_member_pos(json, "title", pos)) (void)parse_json_string_at(json, pos, out.title);
    if (!find_json_member_pos(json, "fastcdc_chunks", pos) || pos >= json.size() || json[pos] != '[') {
        return make_error(ErrorCode::InvalidFormat, "publish manifest missing fastcdc_chunks array");
    }
    size_t scan = pos + 1;
    while (scan < json.size()) {
        const size_t brace = json.find('{', scan);
        const size_t close_array = json.find(']', scan);
        if (brace == std::string_view::npos || (close_array != std::string_view::npos && close_array < brace)) break;
        const size_t end = json.find('}', brace);
        if (end == std::string_view::npos) return make_error(ErrorCode::InvalidFormat, "truncated fastcdc chunk object");
        const std::string_view obj = json.substr(brace, end - brace + 1);
        GpakCdcChunk chunk{};
        size_t cpos = 0;
        std::string hash_hex;
        if (!find_json_member_pos(obj, "offset", cpos) || !parse_json_u64_at(obj, cpos, chunk.offset) ||
            !find_json_member_pos(obj, "size", cpos) || !parse_json_u64_at(obj, cpos, chunk.size) ||
            !find_json_member_pos(obj, "blake3", cpos) || !parse_json_string_at(obj, cpos, hash_hex) ||
            !parse_hex_hash(hash_hex, chunk.blake3)) {
            return make_error(ErrorCode::InvalidFormat, "invalid fastcdc chunk entry");
        }
        out.chunks.push_back(chunk);
        scan = end + 1;
    }
    if (out.chunks.empty()) return make_error(ErrorCode::InvalidFormat, "publish manifest has no fastcdc chunks");
    if (out.total_size == 0) {
        const auto& last = out.chunks.back();
        out.total_size = last.offset + last.size;
    }
    return out;
}

Result<std::vector<std::byte>> GpakPackage::pack(const GpakBuildInput& input) noexcept {
    std::vector<std::byte> header;
    header.reserve(4096);

    write_u32(header, kMagic);
    write_u32(header, kFormatVersion);
    write_u32(header, 0);

    write_u16(header, input.manifest.engine_major);
    write_u16(header, input.manifest.engine_minor);
    write_u32(header, input.manifest.api_version);
    write_u32(header, input.manifest.bytecode_version);
    write_u64(header, input.manifest.capabilities_mask);
    write_str(header, input.manifest.entry_module);
    write_str(header, input.manifest.title);

    const uint32_t chunk_count = static_cast<uint32_t>(input.chunks.size());
    write_u32(header, chunk_count);

    std::vector<GpakChunkEntry> entries;
    std::vector<std::vector<std::byte>> payloads;
    entries.reserve(chunk_count);
    payloads.reserve(chunk_count);

    size_t index_bytes = 0;
    for (uint32_t i = 0; i < chunk_count; ++i) {
        const auto& c = input.chunks[i];
        GpakChunkEntry e;
        e.asset_id = static_cast<uint64_t>(i + 1);
        e.path_hash = fnv1a_64(c.path);
        e.priority = c.priority;
        e.path = c.path;
        e.uncompressed_size = c.data.size();

        std::vector<std::byte> stored = c.data;
        e.compression = ChunkCompression::None;
#if MOONLITE_HAS_ZSTD
        if (input.enable_zstd && c.data.size() >= 64) {
            const size_t bound = ZSTD_compressBound(c.data.size());
            std::vector<std::byte> comp(bound);
            const size_t csz = ZSTD_compress(comp.data(), bound, c.data.data(), c.data.size(), 3);
            if (!ZSTD_isError(csz) && csz < c.data.size()) {
                comp.resize(csz);
                stored = std::move(comp);
                e.compression = ChunkCompression::Zstd;
            }
        }
#endif
        e.size = stored.size();
        e.content_hash = blake3_256(std::span<const std::byte>(stored));
        entries.push_back(e);
        payloads.push_back(std::move(stored));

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

    header.reserve(static_cast<size_t>(data_cursor));
    for (const auto& p : payloads) {
        header.insert(header.end(), p.begin(), p.end());
    }

    return header;
}

Result<GpakPackage> GpakPackage::open_from_memory(std::vector<std::byte> bytes) noexcept {
    GpakPackage pkg;
    if (auto res = parse_header_and_index(std::span<const std::byte>(bytes), bytes.size(),
                                          pkg.manifest_, pkg.entries_);
        !res) {
        return std::unexpected(res.error());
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

Result<std::vector<std::byte>> GpakPackage::decode_chunk_bytes(const GpakChunkEntry& e,
                                                               std::span<const std::byte> raw_slice,
                                                               bool verify_hash) noexcept {
    if (raw_slice.size() != e.size) {
        return make_error(ErrorCode::OutOfBounds, "gpak chunk slice size mismatch");
    }
    if (verify_hash) {
        const Hash256 actual = blake3_256(raw_slice);
        if (actual != e.content_hash) {
            return make_error(ErrorCode::InvalidFormat, "gpak chunk blake3 mismatch");
        }
    }
    if (e.compression == ChunkCompression::None) {
        return std::vector<std::byte>(raw_slice.begin(), raw_slice.end());
    }
    if (e.compression == ChunkCompression::Zstd) {
#if MOONLITE_HAS_ZSTD
        std::vector<std::byte> out(static_cast<size_t>(e.uncompressed_size));
        const size_t rc = ZSTD_decompress(out.data(), out.size(), raw_slice.data(), raw_slice.size());
        if (ZSTD_isError(rc) || rc != e.uncompressed_size) {
            return make_error(ErrorCode::InvalidFormat, "gpak zstd decompression failed");
        }
        return out;
#else
        return make_error(ErrorCode::UnsupportedVersion, "gpak zstd support not compiled in");
#endif
    }
    return make_error(ErrorCode::UnsupportedVersion, "unsupported gpak compression");
}

Result<std::vector<std::byte>> GpakPackage::read_chunk_decoded(std::string_view path, bool verify_hash) const noexcept {
    const GpakChunkEntry* e = find_entry(path);
    if (!e) {
        return make_error(ErrorCode::NotFound, "gpak chunk not found");
    }
    const std::span<const std::byte> slice(blob_.data() + e->offset, static_cast<size_t>(e->size));
    return decode_chunk_bytes(*e, slice, verify_hash);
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

Result<GpakStreamSession> GpakStreamSession::open_file(std::string_view file_path) noexcept {
    std::string pstr(file_path);
    std::FILE* f = std::fopen(pstr.c_str(), "rb");
    if (!f) {
        return make_error(ErrorCode::IoError, "failed to open streaming .gpak file");
    }
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fclose(f);
    if (sz < 0) return make_error(ErrorCode::IoError, "invalid .gpak file size");

    return open_range(static_cast<uint64_t>(sz), [pstr](uint64_t offset, uint64_t size) -> Result<std::vector<std::byte>> {
        std::FILE* fp = std::fopen(pstr.c_str(), "rb");
        if (!fp) return make_error(ErrorCode::IoError, "range fopen failed");
        if (std::fseek(fp, static_cast<long>(offset), SEEK_SET) != 0) {
            std::fclose(fp);
            return make_error(ErrorCode::IoError, "range fseek failed");
        }
        std::vector<std::byte> buf(static_cast<size_t>(size));
        if (size > 0 && std::fread(buf.data(), 1, static_cast<size_t>(size), fp) != static_cast<size_t>(size)) {
            std::fclose(fp);
            return make_error(ErrorCode::IoError, "range fread failed");
        }
        std::fclose(fp);
        return buf;
    });
}

Result<GpakStreamSession> GpakStreamSession::open_url(std::string_view url, uint64_t total_size,
                                                       OpfsCacheBridge* cache) noexcept {
    if (url.empty()) return make_error(ErrorCode::InvalidArgument, "range URL required");
    if (total_size == 0) {
        auto sz = http_range_total_size(url);
        if (!sz) return std::unexpected(sz.error());
        total_size = *sz;
    }
    const std::string url_copy(url);
    auto sess = open_range(total_size, [url_copy](uint64_t offset, uint64_t size) {
        return http_range_fetch(url_copy, offset, size);
    });
    if (!sess) return sess;
    sess->cache_ = cache;
    if (url_copy.rfind("http://", 0) == 0 || url_copy.rfind("https://", 0) == 0) {
        sess->url_ = url_copy;
    }
    return sess;
}

Result<GpakStreamSession> GpakStreamSession::open_published_url(std::string_view gpak_url,
                                                                std::string_view manifest_json,
                                                                OpfsCacheBridge* cache) noexcept {
    auto manifest = GpakPublishManifest::parse_json(manifest_json);
    if (!manifest) return std::unexpected(manifest.error());
    if (gpak_url.empty() || manifest->total_size == 0) {
        return make_error(ErrorCode::InvalidArgument, "published gpak URL/size missing");
    }
    const std::string url_copy(gpak_url);
    const std::vector<GpakCdcChunk> chunks = manifest->chunks;
    auto network_bytes = std::make_shared<uint64_t>(0);
    auto fetcher = [url_copy, chunks, cache, network_bytes](uint64_t offset, uint64_t size)
        -> Result<std::vector<std::byte>> {
        if (size == 0) return std::vector<std::byte>{};
        const uint64_t range_end = offset + size;
        std::vector<std::byte> out(static_cast<size_t>(size), std::byte{0});
        bool any = false;
        for (const auto& c : chunks) {
            const uint64_t c_end = c.offset + c.size;
            if (c_end <= offset || c.offset >= range_end) continue;
            any = true;
            std::vector<std::byte> raw;
            bool have = cache && cache->try_get(c.blake3, raw) && raw.size() == c.size;
            if (!have) {
                auto fetched = http_range_fetch(url_copy, c.offset, c.size);
                if (!fetched) return std::unexpected(fetched.error());
                raw = std::move(*fetched);
                *network_bytes += raw.size();
                if (blake3_256(raw) != c.blake3) {
                    return make_error(ErrorCode::InvalidFormat, "fastcdc chunk hash mismatch");
                }
                if (cache) cache->put(c.blake3, raw);
            }
            const uint64_t from = std::max(offset, c.offset);
            const uint64_t to = std::min(range_end, c_end);
            if (to > from) {
                std::memcpy(out.data() + static_cast<size_t>(from - offset),
                            raw.data() + static_cast<size_t>(from - c.offset),
                            static_cast<size_t>(to - from));
            }
        }
        if (!any) return http_range_fetch(url_copy, offset, size);
        return out;
    };
    auto sess = open_range(manifest->total_size, fetcher);
    if (!sess) return sess;
    sess->cache_ = cache;
    sess->network_bytes_ = std::move(network_bytes);
    return sess;
}

Result<GpakStreamSession> GpakStreamSession::open_range(uint64_t total_size, RangeFetchFn fetcher) noexcept {
    if (!fetcher || total_size < 16) {
        return make_error(ErrorCode::InvalidArgument, "invalid range stream source");
    }
    // Fetch initial boot header window (< 100 KB per engine_design.md §6, or full file if smaller)
    const uint64_t hdr_read = std::min<uint64_t>(total_size, 100ULL * 1024ULL);
    auto hdr_res = fetcher(0, hdr_read);
    if (!hdr_res) return std::unexpected(hdr_res.error());

    GpakStreamSession sess;
    sess.fetcher_ = std::move(fetcher);
    sess.bytes_streamed_ += hdr_res->size();
    if (auto pres = parse_header_and_index(*hdr_res, total_size, sess.manifest_, sess.entries_); !pres) {
        return std::unexpected(pres.error());
    }
    return sess;
}

VoidResult GpakStreamSession::fetch_essential() noexcept {
    for (const auto& e : entries_) {
        if (e.priority == ChunkPriority::Essential || e.priority == ChunkPriority::Bytecode) {
            if (fetched_chunks_.find(e.path) != fetched_chunks_.end()) continue;
            std::vector<std::byte> raw;
            if (!cache_ || !cache_->try_get(e.content_hash, raw)) {
                auto fetched = fetcher_(e.offset, e.size);
                if (!fetched) return std::unexpected(fetched.error());
                raw = std::move(*fetched);
                bytes_streamed_ += raw.size();
                if (cache_) cache_->put(e.content_hash, raw);
            }
            auto dec = GpakPackage::decode_chunk_bytes(e, raw, true);
            if (!dec) return std::unexpected(dec.error());
            fetched_chunks_[e.path] = std::move(*dec);
        }
    }
    return {};
}

TaskId GpakStreamSession::request_chunk_async(TaskGraph& tg, std::string_view path) noexcept {
    std::string pstr(path);
#if defined(__EMSCRIPTEN__)
    if (!url_.empty()) {
        struct BrowserFetchState {
            bool started{false};
            uint32_t request_id{0};
        };
        auto state = std::make_shared<BrowserFetchState>();
        return tg.add_task("Gpak.StreamChunkAsync", [this, pstr, state]() -> Result<TaskState> {
            if (fetched_chunks_.find(pstr) != fetched_chunks_.end()) return TaskState::Completed;
            for (const auto& e : entries_) {
                if (e.path != pstr) continue;
                std::vector<std::byte> raw;
                if (!cache_ || !cache_->try_get(e.content_hash, raw) || raw.size() != e.size) {
                    if (!state->started) {
                        state->request_id = http_range_prefetch_start(url_, e.offset, e.size);
                        state->started = true;
                        if (state->request_id == 0) {
                            return make_error(ErrorCode::IoError, "browser async range fetch failed to start");
                        }
                    }
                    raw.resize(static_cast<size_t>(e.size));
                    const HttpRangePrefetchStatus st = http_range_prefetch_poll(state->request_id, raw);
                    if (st == HttpRangePrefetchStatus::Pending) return TaskState::Running;
                    if (st != HttpRangePrefetchStatus::Ready) {
                        return make_error(ErrorCode::IoError, "browser async range fetch failed");
                    }
                    if (raw.size() != e.size) {
                        return make_error(ErrorCode::OutOfBounds, "browser async range returned short body");
                    }
                    bytes_streamed_ += raw.size();
                    if (cache_) cache_->put(e.content_hash, raw);
                }
                auto dec = GpakPackage::decode_chunk_bytes(e, raw, true);
                if (!dec) return std::unexpected(dec.error());
                fetched_chunks_[pstr] = std::move(*dec);
                return TaskState::Completed;
            }
            return make_error(ErrorCode::NotFound, "streaming chunk missing from manifest");
        });
    }
#endif
    return tg.add_task("Gpak.StreamChunk", [this, pstr]() -> Result<TaskState> {
        if (fetched_chunks_.find(pstr) != fetched_chunks_.end()) return TaskState::Completed;
        for (const auto& e : entries_) {
            if (e.path == pstr) {
                std::vector<std::byte> raw;
                if (!cache_ || !cache_->try_get(e.content_hash, raw)) {
                    auto fetched = fetcher_(e.offset, e.size);
                    if (!fetched) return std::unexpected(fetched.error());
                    raw = std::move(*fetched);
                    bytes_streamed_ += raw.size();
                    if (cache_) cache_->put(e.content_hash, raw);
                }
                auto dec = GpakPackage::decode_chunk_bytes(e, raw, true);
                if (!dec) return std::unexpected(dec.error());
                fetched_chunks_[pstr] = std::move(*dec);
                return TaskState::Completed;
            }
        }
        return make_error(ErrorCode::NotFound, "streaming chunk missing from manifest");
    });
}

bool GpakStreamSession::is_chunk_cached(std::string_view path) const noexcept {
    return fetched_chunks_.find(std::string(path)) != fetched_chunks_.end();
}

Result<std::vector<std::byte>> GpakStreamSession::read_chunk_decoded(std::string_view path) noexcept {
    std::string pstr(path);
    if (auto it = fetched_chunks_.find(pstr); it != fetched_chunks_.end()) {
        return it->second;
    }
    for (const auto& e : entries_) {
        if (e.path == pstr) {
            std::vector<std::byte> raw;
            if (!cache_ || !cache_->try_get(e.content_hash, raw)) {
                auto fetched = fetcher_(e.offset, e.size);
                if (!fetched) return std::unexpected(fetched.error());
                raw = std::move(*fetched);
                bytes_streamed_ += raw.size();
                if (cache_) cache_->put(e.content_hash, raw);
            }
            auto dec = GpakPackage::decode_chunk_bytes(e, raw, true);
            if (!dec) return std::unexpected(dec.error());
            fetched_chunks_[pstr] = *dec;
            return dec;
        }
    }
    return make_error(ErrorCode::NotFound, "chunk not found in stream session");
}

} // namespace moonlite
