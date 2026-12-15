#include "asset_database_service.hpp"

#include "asset_importer.hpp"
#include "ktx2_encoder.hpp"

#include "moonlite/core/hash.hpp"
#include "moonlite/render/ktx2_asset.hpp"

#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <system_error>

namespace moonlite::forge {

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kThumbnailSize = 128;

std::string lower_extension(const fs::path& path) {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    return ext;
}

bool is_supported_asset_file(const fs::path& path) {
    const std::string ext = lower_extension(path);
    static const char* kSupported[] = {
        ".mesh", ".anim", ".ktx2", ".mat", ".scene", ".prefab", ".gltf", ".glb",
        ".png", ".jpg", ".jpeg", ".wav", ".ogg", ".mp3", ".luau", ".ttf", ".otf"};
    for (const char* e : kSupported) {
        if (ext == e) return true;
    }
    return false;
}

bool ends_with_meta(const fs::path& path) {
    const std::string name = path.filename().string();
    return name.size() > 5 && name.compare(name.size() - 5, 5, ".meta") == 0;
}

std::string compression_name(render::Ktx2Compression compression) {
    switch (compression) {
        case render::Ktx2Compression::BC7: return "bc7";
        case render::Ktx2Compression::ASTC4x4: return "astc";
        case render::Ktx2Compression::None:
        default: return "none";
    }
}

bool read_file_bytes(const fs::path& path, std::vector<std::byte>& out) {
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    if (size < 0) {
        std::fclose(f);
        return false;
    }
    std::rewind(f);
    out.resize(static_cast<size_t>(size));
    const bool ok = size == 0 || std::fread(out.data(), 1, static_cast<size_t>(size), f) == static_cast<size_t>(size);
    std::fclose(f);
    return ok;
}

bool read_file_text(const fs::path& path, std::string& out) {
    std::vector<std::byte> bytes;
    if (!read_file_bytes(path, bytes)) return false;
    out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return true;
}

void resize_rgba_nearest(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst,
                         uint32_t dw, uint32_t dh) {
    std::memset(dst, 0, static_cast<size_t>(dw) * dh * 4);
    if (sw == 0 || sh == 0) return;
    const float scale = std::min(static_cast<float>(dw) / static_cast<float>(sw),
                                 static_cast<float>(dh) / static_cast<float>(sh));
    const uint32_t rw = std::max(1u, static_cast<uint32_t>(std::lround(sw * scale)));
    const uint32_t rh = std::max(1u, static_cast<uint32_t>(std::lround(sh * scale)));
    const uint32_t ox = (dw - rw) / 2;
    const uint32_t oy = (dh - rh) / 2;
    for (uint32_t y = 0; y < rh; ++y) {
        const uint32_t sy = std::min(sh - 1, static_cast<uint32_t>((uint64_t)y * sh / rh));
        for (uint32_t x = 0; x < rw; ++x) {
            const uint32_t sx = std::min(sw - 1, static_cast<uint32_t>((uint64_t)x * sw / rw));
            const uint8_t* sp = src + (static_cast<size_t>(sy) * sw + sx) * 4;
            uint8_t* dp = dst + (static_cast<size_t>(oy + y) * dw + (ox + x)) * 4;
            std::memcpy(dp, sp, 4);
        }
    }
}

bool write_rgba_thumbnail_png(const fs::path& thumb_path, const uint8_t* rgba,
                              uint32_t w, uint32_t h) {
    std::error_code ec;
    if (!thumb_path.parent_path().empty()) fs::create_directories(thumb_path.parent_path(), ec);
    std::vector<uint8_t> resized(static_cast<size_t>(kThumbnailSize) * kThumbnailSize * 4);
    resize_rgba_nearest(rgba, w, h, resized.data(), kThumbnailSize, kThumbnailSize);
    return stbi_write_png(thumb_path.string().c_str(), static_cast<int>(kThumbnailSize),
                          static_cast<int>(kThumbnailSize), 4, resized.data(),
                          static_cast<int>(kThumbnailSize * 4)) != 0;
}

bool decode_ktx2_level0(const fs::path& path, std::vector<uint8_t>& rgba,
                        uint32_t& width, uint32_t& height) {
    std::vector<std::byte> bytes;
    if (!read_file_bytes(path, bytes)) return false;
    auto parsed = render::Ktx2Texture::parse(bytes);
    if (!parsed) return false;
    auto level = parsed->decode_level_rgba8(0);
    if (!level) return false;
    width = parsed->pixel_width;
    height = parsed->pixel_height;
    rgba = std::move(*level);
    return rgba.size() >= static_cast<size_t>(width) * height * 4;
}

} // namespace

AssetDatabase::AssetDatabase(std::filesystem::path root) noexcept : root_(std::move(root)) {}

std::string AssetDatabase::relative_path(const std::filesystem::path& path) const {
    std::error_code ec;
    const fs::path abs_path = fs::weakly_canonical(path, ec);
    const fs::path abs_root = fs::weakly_canonical(root_, ec);
    if (!ec) {
        const fs::path rel = fs::relative(abs_path, abs_root, ec);
        if (!ec && !rel.empty()) {
            const std::string generic = rel.generic_string();
            if (generic != ".." && generic.rfind("../", 0) != 0) return generic;
        }
    }
    return path.generic_string();
}

bool AssetDatabase::read_bytes(const std::filesystem::path& path, std::vector<std::byte>& out) const noexcept {
    return read_file_bytes(path, out);
}

bool AssetDatabase::write_bytes(const std::filesystem::path& path, std::span<const std::byte> data) const noexcept {
    std::error_code ec;
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path(), ec);
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

bool AssetDatabase::write_meta_file(const std::filesystem::path& asset_path,
                                    const asset::AssetRecord& rec) const noexcept {
    const std::string json = rec.serialize_json();
    fs::path meta_path = asset_path;
    meta_path += ".meta";
    return write_bytes(meta_path, std::as_bytes(std::span{json.data(), json.size()}));
}

const asset::AssetRecord* AssetDatabase::find_by_guid(std::string_view guid) const noexcept {
    const auto it = records_.find(std::string(guid));
    return it == records_.end() ? nullptr : &it->second;
}

std::string AssetDatabase::path_for_guid(std::string_view guid) const {
    const auto it = guid_to_path_.find(std::string(guid));
    return it == guid_to_path_.end() ? std::string{} : it->second;
}

std::string AssetDatabase::guid_for_path(const std::filesystem::path& path) const {
    const auto it = path_to_guid_.find(relative_path(path));
    return it == path_to_guid_.end() ? std::string{} : it->second;
}

bool AssetDatabase::ensure_thumbnail(const std::filesystem::path& asset_path,
                                     asset::AssetRecord& rec) noexcept {
    if (rec.guid.empty()) return false;
    if (rec.thumbnail.empty()) rec.thumbnail = asset::thumbnail_vfs_path(rec.guid);
    const fs::path thumb_path = root_ / rec.thumbnail;
    std::error_code ec;
    if (fs::exists(thumb_path, ec) && fs::file_size(thumb_path, ec) > 0) return true;

    const std::string ext = lower_extension(asset_path);
    if (ext == ".ktx2") {
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        if (decode_ktx2_level0(asset_path, rgba, w, h)) {
            if (write_rgba_thumbnail_png(thumb_path, rgba.data(), w, h)) return true;
        }
    } else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga") {
        int w = 0, h = 0, comp = 0;
        if (stbi_uc* pixels = stbi_load(asset_path.string().c_str(), &w, &h, &comp, 4)) {
            const bool ok = w > 0 && h > 0 &&
                            write_rgba_thumbnail_png(thumb_path, pixels, static_cast<uint32_t>(w),
                                                     static_cast<uint32_t>(h));
            stbi_image_free(pixels);
            if (ok) return true;
        }
    }
    return generate_swatch_thumbnail(thumb_path, rec.guid, rec.type);
}

bool AssetDatabase::generate_swatch_thumbnail(const std::filesystem::path& thumb_path,
                                              std::string_view seed,
                                              std::string_view type) const noexcept {
    const auto hs = blake3_256(seed);
    const auto ht = blake3_256(type);
    uint64_t h = 0;
    for (size_t i = 0; i < 8; ++i) {
        h = (h << 8) | static_cast<uint64_t>(hs[i] ^ ht[i]);
    }
    const uint8_t r = static_cast<uint8_t>(70 + (h & 0x7Fu));
    const uint8_t g = static_cast<uint8_t>(70 + ((h >> 8) & 0x7Fu));
    const uint8_t b = static_cast<uint8_t>(70 + ((h >> 16) & 0x7Fu));
    std::vector<uint8_t> pixels(static_cast<size_t>(kThumbnailSize) * kThumbnailSize * 4);
    for (uint32_t y = 0; y < kThumbnailSize; ++y) {
        for (uint32_t x = 0; x < kThumbnailSize; ++x) {
            const float t = static_cast<float>(y) / static_cast<float>(kThumbnailSize - 1);
            const uint8_t shade = static_cast<uint8_t>(170 + static_cast<int>(t * 60.0f));
            uint8_t* p = pixels.data() + (static_cast<size_t>(y) * kThumbnailSize + x) * 4;
            p[0] = static_cast<uint8_t>((r * shade) / 255);
            p[1] = static_cast<uint8_t>((g * shade) / 255);
            p[2] = static_cast<uint8_t>((b * shade) / 255);
            p[3] = 255;
        }
    }
    return write_rgba_thumbnail_png(thumb_path, pixels.data(), kThumbnailSize, kThumbnailSize);
}

bool AssetDatabase::ensure_meta_internal(const std::filesystem::path& asset_path,
                                         bool generate_thumbnail,
                                         bool* created, bool* updated,
                                         bool* hash_changed) noexcept {
    if (created) *created = false;
    if (updated) *updated = false;
    if (hash_changed) *hash_changed = false;
    std::error_code ec;
    if (!fs::exists(asset_path, ec) || !fs::is_regular_file(asset_path, ec)) {
        last_error_ = "asset file not found";
        return false;
    }
    const std::string rel = relative_path(asset_path);
    fs::path meta_path = asset_path;
    meta_path += ".meta";

    asset::AssetRecord rec;
    bool had_meta = false;
    if (fs::exists(meta_path, ec)) {
        std::string meta_text;
        if (read_file_text(meta_path, meta_text)) {
            auto parsed = asset::AssetRecord::parse_json(meta_text);
            if (parsed) {
                rec = *parsed;
                had_meta = true;
            }
        }
    }

    if (!had_meta) {
        const auto old = path_to_guid_.find(rel);
        if (old != path_to_guid_.end()) rec.guid = old->second;
        else if (!rec.guid.empty() && asset::is_valid_asset_guid(rec.guid)) {
            // keep parsed guid if any
        } else {
            rec.guid = asset::AssetGuid::generate(rel).hex;
        }
        if (created) *created = true;
    }
    if (rec.type.empty()) rec.type = asset::asset_type_from_path(asset_path.string());

    std::vector<std::byte> bytes;
    if (!read_bytes(asset_path, bytes)) {
        last_error_ = "failed to read asset bytes";
        return false;
    }
    const std::string hash = asset::asset_blake3_hex(bytes);
    bool content_changed = false;
    if (rec.blake3.empty()) {
        rec.blake3 = hash;
        content_changed = true;
    } else if (rec.blake3 != hash) {
        rec.blake3 = hash;
        content_changed = true;
        if (hash_changed) *hash_changed = true;
        if (updated) *updated = true;
    }
    if (!had_meta && content_changed && updated) *updated = true;

    std::string previous_thumb = rec.thumbnail;
    if (generate_thumbnail) {
        if (!ensure_thumbnail(asset_path, rec)) {
            if (updated) *updated = true;
        }
    }

    if (!had_meta || content_changed || rec.thumbnail != previous_thumb || !fs::exists(meta_path, ec)) {
        if (!write_meta_file(asset_path, rec)) {
            last_error_ = "failed to write .meta";
            return false;
        }
    }

    const auto existing_guid_path = guid_to_path_.find(rec.guid);
    if (existing_guid_path != guid_to_path_.end() && existing_guid_path->second != rel) {
        path_to_guid_.erase(existing_guid_path->second);
    }
    guid_to_path_[rec.guid] = rel;
    path_to_guid_[rel] = rec.guid;
    records_[rec.guid] = rec;
    return true;
}

bool AssetDatabase::ensure_meta(const std::filesystem::path& asset_path, bool generate_thumbnail) noexcept {
    return ensure_meta_internal(asset_path, generate_thumbnail, nullptr, nullptr, nullptr);
}

bool AssetDatabase::refresh_asset(const std::filesystem::path& asset_path, bool* out_changed) noexcept {
    bool changed = false;
    const bool ok = ensure_meta_internal(asset_path, false, nullptr, nullptr, &changed);
    if (out_changed) *out_changed = changed;
    return ok;
}

AssetScanStats AssetDatabase::scan(bool generate_thumbnails) noexcept {
    AssetScanStats stats;
    std::error_code ec;
    if (!fs::exists(root_, ec)) return stats;
    for (fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) break;
        const fs::directory_entry& entry = *it;
        if (entry.is_directory(ec)) {
            const std::string name = entry.path().filename().string();
            if (name == ".git" || name == ".moonlite" || name == "node_modules" ||
                name == "out" || name == "build") {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (!entry.is_regular_file(ec)) continue;
        if (ends_with_meta(entry.path())) continue;
        if (!is_supported_asset_file(entry.path())) continue;
        ++stats.total;
        bool created = false;
        bool updated = false;
        bool changed = false;
        if (ensure_meta_internal(entry.path(), generate_thumbnails, &created, &updated, &changed)) {
            if (created) ++stats.created_meta;
            if (updated) ++stats.updated_meta;
            if (changed) {
                const std::string guid = guid_for_path(entry.path());
                if (!guid.empty()) stats.changed_guids.push_back(guid);
            }
        }
    }
    return stats;
}

asset::AssetRecord* AssetDatabase::record_for_import(const std::filesystem::path& asset_path,
                                                     std::string_view source,
                                                     std::string_view compression) {
    if (!fs::exists(asset_path)) {
        last_error_ = "imported output missing";
        return nullptr;
    }
    std::vector<std::byte> bytes;
    if (!read_bytes(asset_path, bytes)) {
        last_error_ = "failed to read imported asset";
        return nullptr;
    }
    const std::string rel = relative_path(asset_path);
    asset::AssetRecord rec;
    fs::path meta_path = asset_path;
    meta_path += ".meta";
    std::error_code ec;
    if (fs::exists(meta_path, ec)) {
        std::string meta_text;
        if (read_file_text(meta_path, meta_text)) {
            if (auto parsed = asset::AssetRecord::parse_json(meta_text)) rec = *parsed;
        }
    }
    if (!asset::is_valid_asset_guid(rec.guid)) {
        const auto old = path_to_guid_.find(rel);
        if (old != path_to_guid_.end()) rec.guid = old->second;
        else rec.guid = asset::AssetGuid::generate(rel).hex;
    }
    rec.format_version = asset::AssetRecord::kFormatVersion;
    rec.type = asset::asset_type_from_path(asset_path.string());
    rec.blake3 = asset::asset_blake3_hex(bytes);
    rec.source = std::string(source);
    rec.importer = "forge";
    rec.importer_version = "0.1";
    rec.import_compression = std::string(compression);
    rec.import_generate_mips = true;
    if (rec.import_oriented.empty()) rec.import_oriented = "none";
    rec.thumbnail = asset::thumbnail_vfs_path(rec.guid);
    (void)ensure_thumbnail(asset_path, rec);
    if (!write_meta_file(asset_path, rec)) {
        last_error_ = "failed to write imported .meta";
        return nullptr;
    }
    const auto existing_guid_path = guid_to_path_.find(rec.guid);
    if (existing_guid_path != guid_to_path_.end() && existing_guid_path->second != rel) {
        path_to_guid_.erase(existing_guid_path->second);
    }
    guid_to_path_[rec.guid] = rel;
    path_to_guid_[rel] = rec.guid;
    auto& stored = records_[rec.guid];
    stored = rec;
    return &stored;
}

Result<std::vector<ImportedAsset>> AssetDatabase::import_gltf(
    const std::filesystem::path& gltf_path,
    const std::filesystem::path& out_dir,
    render::Ktx2Compression compression) noexcept {
    auto summary = import_gltf_to_dir(gltf_path.string(), out_dir.string(), compression);
    if (!summary) return std::unexpected(summary.error());
    const std::string source = relative_path(gltf_path);
    const std::string comp = compression_name(compression);
    std::vector<ImportedAsset> imported;
    imported.reserve(summary->output_files.size());
    for (const std::string& file : summary->output_files) {
        const fs::path out_path(file);
        asset::AssetRecord* rec = record_for_import(out_path, source, comp);
        if (!rec) {
            return make_error(ErrorCode::InternalError, last_error_.empty() ? "failed to register import" : last_error_);
        }
        ImportedAsset asset;
        asset.path = relative_path(out_path);
        asset.guid = rec->guid;
        asset.thumbnail = rec->thumbnail;
        asset.blake3 = rec->blake3;
        imported.push_back(std::move(asset));
    }
    return imported;
}

Result<ImportedAsset> AssetDatabase::import_texture(
    const std::filesystem::path& image_path,
    const std::filesystem::path& out_dir,
    render::Ktx2Compression compression) noexcept {
    std::error_code ec;
    if (!fs::exists(image_path, ec)) {
        return make_error(ErrorCode::NotFound, "texture source file not found");
    }
    int w = 0, h = 0, comp = 0;
    stbi_uc* pixels = stbi_load(image_path.string().c_str(), &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        return make_error(ErrorCode::InvalidFormat, "failed to decode texture image");
    }
    std::span<const uint8_t> rgba(pixels, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    auto ktx = pack_rgba8_offline(static_cast<uint32_t>(w), static_cast<uint32_t>(h), rgba,
                                  true, true, compression);
    stbi_image_free(pixels);
    if (!ktx) return std::unexpected(ktx.error());

    std::string stem = image_path.stem().string();
    if (stem.empty()) stem = "texture";
    fs::create_directories(out_dir, ec);
    const fs::path out_path = out_dir / (stem + ".ktx2");
    if (!write_bytes(out_path, *ktx)) {
        return make_error(ErrorCode::IoError, "failed to write imported .ktx2");
    }
    asset::AssetRecord* rec = record_for_import(out_path, relative_path(image_path), compression_name(compression));
    if (!rec) {
        return make_error(ErrorCode::InternalError, last_error_.empty() ? "failed to register texture" : last_error_);
    }
    // Prefer the original image for the thumbnail when the KTX2 decoder cannot render compressed blocks.
    const fs::path thumb_path = root_ / rec->thumbnail;
    if (stbi_uc* src_pixels = stbi_load(image_path.string().c_str(), &w, &h, &comp, 4)) {
        if (w > 0 && h > 0) {
            (void)write_rgba_thumbnail_png(thumb_path, src_pixels, static_cast<uint32_t>(w),
                                           static_cast<uint32_t>(h));
        }
        stbi_image_free(src_pixels);
    }
    ImportedAsset asset;
    asset.path = relative_path(out_path);
    asset.guid = rec->guid;
    asset.thumbnail = rec->thumbnail;
    asset.blake3 = rec->blake3;
    return asset;
}

} // namespace moonlite::forge
