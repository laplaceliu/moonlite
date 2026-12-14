#include "moonlite/render/mesh_asset.hpp"

#include <cstring>

namespace moonlite::render {

namespace {
void append_bytes(std::vector<std::byte>& out, const void* ptr, size_t n) noexcept {
    const auto* b = static_cast<const std::byte*>(ptr);
    out.insert(out.end(), b, b + n);
}
} // namespace

Result<std::vector<std::byte>> MeshAsset::serialize(const MeshAsset& mesh) noexcept {
    std::vector<std::byte> out;
    out.reserve(64 + mesh.vertices.size() * sizeof(QuantizedVertex) +
                mesh.indices.size() * sizeof(uint32_t) + mesh.lods.size() * sizeof(MeshLod));

    const uint32_t magic = kMagic;
    const uint32_t ver = kVersion;
    const uint32_t vcount = static_cast<uint32_t>(mesh.vertices.size());
    const uint32_t icount = static_cast<uint32_t>(mesh.indices.size());
    const uint32_t lcount = static_cast<uint32_t>(mesh.lods.size());

    append_bytes(out, &magic, sizeof(magic));
    append_bytes(out, &ver, sizeof(ver));
    append_bytes(out, &mesh.bounds, sizeof(mesh.bounds));
    append_bytes(out, &vcount, sizeof(vcount));
    append_bytes(out, &icount, sizeof(icount));
    append_bytes(out, &lcount, sizeof(lcount));
    if (vcount > 0) append_bytes(out, mesh.vertices.data(), vcount * sizeof(QuantizedVertex));
    if (icount > 0) append_bytes(out, mesh.indices.data(), icount * sizeof(uint32_t));
    if (lcount > 0) append_bytes(out, mesh.lods.data(), lcount * sizeof(MeshLod));
    return out;
}

Result<MeshAsset> MeshAsset::deserialize(std::span<const std::byte> data) noexcept {
    constexpr size_t kHdrSize = 8 + sizeof(Aabb) + 12;
    if (data.size() < kHdrSize) {
        return make_error(ErrorCode::InvalidFormat, "mesh header truncated");
    }
    size_t pos = 0;
    auto read_raw = [&](void* dst, size_t n) -> bool {
        if (n > data.size() - pos) return false;
        std::memcpy(dst, data.data() + pos, n);
        pos += n;
        return true;
    };

    uint32_t magic = 0, ver = 0, vcount = 0, icount = 0, lcount = 0;
    MeshAsset mesh;
    if (!read_raw(&magic, sizeof(magic)) || !read_raw(&ver, sizeof(ver)) ||
        !read_raw(&mesh.bounds, sizeof(mesh.bounds)) ||
        !read_raw(&vcount, sizeof(vcount)) || !read_raw(&icount, sizeof(icount)) ||
        !read_raw(&lcount, sizeof(lcount))) {
        return make_error(ErrorCode::InvalidFormat, "mesh header malformed");
    }
    if (magic != kMagic) return make_error(ErrorCode::InvalidFormat, "invalid mesh magic");
    if (ver != kVersion) return make_error(ErrorCode::UnsupportedVersion, "unsupported mesh version");

    const size_t rem = data.size() - pos;
    const size_t vbytes = size_t(vcount) * sizeof(QuantizedVertex);
    const size_t ibytes = size_t(icount) * sizeof(uint32_t);
    const size_t lbytes = size_t(lcount) * sizeof(MeshLod);
    if (vbytes > rem || ibytes > rem - vbytes || lbytes > rem - vbytes - ibytes) {
        return make_error(ErrorCode::OutOfBounds, "mesh payload out of bounds");
    }

    mesh.vertices.resize(vcount);
    mesh.indices.resize(icount);
    mesh.lods.resize(lcount);
    if (vbytes > 0) read_raw(mesh.vertices.data(), vbytes);
    if (ibytes > 0) read_raw(mesh.indices.data(), ibytes);
    if (lbytes > 0) read_raw(mesh.lods.data(), lbytes);
    return mesh;
}

MeshAsset MeshAsset::make_unit_cube() noexcept {
    MeshAsset m;
    m.bounds = Aabb{{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}};
    m.vertices = {
        {{-16384, -16384,  16384}, {0, 0, 32767}, {0, 0}, 1, 0},
        {{ 16384, -16384,  16384}, {0, 0, 32767}, {32767, 0}, 1, 0},
        {{ 16384,  16384,  16384}, {0, 0, 32767}, {32767, 32767}, 1, 0},
        {{-16384,  16384,  16384}, {0, 0, 32767}, {0, 32767}, 1, 0},
        {{-16384, -16384, -16384}, {0, 0, -32767}, {0, 0}, 1, 0},
        {{ 16384, -16384, -16384}, {0, 0, -32767}, {32767, 0}, 1, 0},
        {{ 16384,  16384, -16384}, {0, 0, -32767}, {32767, 32767}, 1, 0},
        {{-16384,  16384, -16384}, {0, 0, -32767}, {0, 32767}, 1, 0},
    };
    m.indices = {
        0, 1, 2, 2, 3, 0, 1, 5, 6, 6, 2, 1,
        7, 6, 5, 5, 4, 7, 4, 0, 3, 3, 7, 4,
        4, 5, 1, 1, 0, 4, 3, 2, 6, 6, 7, 3,
    };
    m.lods = {{0, static_cast<uint32_t>(m.indices.size()), 0.0f}};
    return m;
}

} // namespace moonlite::render
