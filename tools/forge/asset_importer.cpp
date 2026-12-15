#include "asset_importer.hpp"

#include "moonlite/anim/animation.hpp"
#include "moonlite/core/math.hpp"
#include "ktx2_encoder.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/render/mesh_asset.hpp"

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#include <meshoptimizer.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_FAILURE_STRINGS
#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace moonlite::forge {

namespace {

bool write_bytes(const std::filesystem::path& path, std::span<const std::byte> data) noexcept {
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

int16_t quantize_snorm16(float v) noexcept {
    const float clamped = std::clamp(v, -1.0f, 1.0f);
    return static_cast<int16_t>(std::lround(clamped * 32767.0f));
}

int16_t quantize_unorm16_signed(float v) noexcept {
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<int16_t>(std::lround(clamped * 32767.0f));
}

struct FloatVertex {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
};

} // namespace

Result<GltfImportSummary> import_gltf_to_dir(std::string_view gltf_path, std::string_view out_dir,
                                              render::Ktx2Compression compression) noexcept {
    std::error_code ec;
    const std::filesystem::path out_root(out_dir);
    std::filesystem::create_directories(out_root, ec);

    cgltf_options options{};
    cgltf_data* data = nullptr;
    const std::string path_str(gltf_path);
    if (cgltf_parse_file(&options, path_str.c_str(), &data) != cgltf_result_success) {
        return make_error(ErrorCode::InvalidFormat, "cgltf_parse_file failed");
    }
    if (cgltf_load_buffers(&options, data, path_str.c_str()) != cgltf_result_success) {
        cgltf_free(data);
        return make_error(ErrorCode::IoError, "cgltf_load_buffers failed");
    }

    GltfImportSummary summary;

    // 1. Export meshes (.mesh via meshoptimizer)
    for (cgltf_size mi = 0; mi < data->meshes_count; ++mi) {
        const cgltf_mesh& gmesh = data->meshes[mi];
        if (gmesh.primitives_count == 0) continue;
        const cgltf_primitive& prim = gmesh.primitives[0];

        const cgltf_accessor* pos_acc = nullptr;
        const cgltf_accessor* nrm_acc = nullptr;
        const cgltf_accessor* uv_acc = nullptr;
        for (cgltf_size ai = 0; ai < prim.attributes_count; ++ai) {
            if (prim.attributes[ai].type == cgltf_attribute_type_position) pos_acc = prim.attributes[ai].data;
            else if (prim.attributes[ai].type == cgltf_attribute_type_normal) nrm_acc = prim.attributes[ai].data;
            else if (prim.attributes[ai].type == cgltf_attribute_type_texcoord) uv_acc = prim.attributes[ai].data;
        }
        if (!pos_acc || pos_acc->count == 0) continue;

        std::vector<FloatVertex> raw_verts(pos_acc->count);
        Aabb bounds{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        for (cgltf_size vi = 0; vi < pos_acc->count; ++vi) {
            float p[3]{0, 0, 0}, n[3]{0, 0, 1}, uv[2]{0, 0};
            cgltf_accessor_read_float(pos_acc, vi, p, 3);
            if (nrm_acc && vi < nrm_acc->count) cgltf_accessor_read_float(nrm_acc, vi, n, 3);
            if (uv_acc && vi < uv_acc->count) cgltf_accessor_read_float(uv_acc, vi, uv, 2);
            raw_verts[vi] = {p[0], p[1], p[2], n[0], n[1], n[2], uv[0], uv[1]};
            bounds.min.x = std::min(bounds.min.x, p[0]);
            bounds.min.y = std::min(bounds.min.y, p[1]);
            bounds.min.z = std::min(bounds.min.z, p[2]);
            bounds.max.x = std::max(bounds.max.x, p[0]);
            bounds.max.y = std::max(bounds.max.y, p[1]);
            bounds.max.z = std::max(bounds.max.z, p[2]);
        }

        std::vector<uint32_t> raw_indices;
        if (prim.indices) {
            raw_indices.resize(prim.indices->count);
            for (cgltf_size ii = 0; ii < prim.indices->count; ++ii) {
                raw_indices[ii] = static_cast<uint32_t>(cgltf_accessor_read_index(prim.indices, ii));
            }
        } else {
            raw_indices.resize(pos_acc->count);
            for (size_t ii = 0; ii < raw_indices.size(); ++ii) raw_indices[ii] = static_cast<uint32_t>(ii);
        }

        // meshoptimizer: vertex remap + cache + overdraw + fetch optimization
        std::vector<unsigned int> remap(raw_indices.size());
        const size_t unique_verts = meshopt_generateVertexRemap(
            remap.data(), raw_indices.data(), raw_indices.size(),
            raw_verts.data(), raw_verts.size(), sizeof(FloatVertex));

        std::vector<uint32_t> opt_indices(raw_indices.size());
        std::vector<FloatVertex> opt_verts(unique_verts);
        meshopt_remapIndexBuffer(opt_indices.data(), raw_indices.data(), raw_indices.size(), remap.data());
        meshopt_remapVertexBuffer(opt_verts.data(), raw_verts.data(), raw_verts.size(), sizeof(FloatVertex), remap.data());

        meshopt_optimizeVertexCache(opt_indices.data(), opt_indices.data(), opt_indices.size(), unique_verts);
        meshopt_optimizeOverdraw(opt_indices.data(), opt_indices.data(), opt_indices.size(),
                                 &opt_verts[0].px, unique_verts, sizeof(FloatVertex), 1.05f);
        meshopt_optimizeVertexFetch(opt_verts.data(), opt_indices.data(), opt_indices.size(),
                                    opt_verts.data(), unique_verts, sizeof(FloatVertex));

        // Automatic LOD0 + LOD1 (50%) via meshopt_simplify
        render::MeshAsset mesh_out;
        mesh_out.bounds = bounds;
        mesh_out.indices = opt_indices;
        mesh_out.lods.push_back(render::MeshLod{0, static_cast<uint32_t>(opt_indices.size()), 0.5f});

        if (opt_indices.size() >= 24) {
            const size_t target_idx = std::max<size_t>(12, (opt_indices.size() / 2 / 3) * 3);
            std::vector<uint32_t> lod1(opt_indices.size());
            const size_t lod1_count = meshopt_simplify(
                lod1.data(), opt_indices.data(), opt_indices.size(),
                &opt_verts[0].px, unique_verts, sizeof(FloatVertex), target_idx, 0.05f);
            if (lod1_count > 0 && lod1_count < opt_indices.size()) {
                const uint32_t first = static_cast<uint32_t>(mesh_out.indices.size());
                mesh_out.indices.insert(mesh_out.indices.end(), lod1.begin(), lod1.begin() + static_cast<ptrdiff_t>(lod1_count));
                mesh_out.lods.push_back(render::MeshLod{first, static_cast<uint32_t>(lod1_count), 0.1f});
            }
        }

        const Vec3 center = bounds.center();
        const Vec3 ext = bounds.extents();
        const float inv_x = ext.x > 1e-6f ? 1.0f / ext.x : 1.0f;
        const float inv_y = ext.y > 1e-6f ? 1.0f / ext.y : 1.0f;
        const float inv_z = ext.z > 1e-6f ? 1.0f / ext.z : 1.0f;

        mesh_out.vertices.reserve(opt_verts.size());
        for (const FloatVertex& fv : opt_verts) {
            render::QuantizedVertex qv{};
            qv.pos[0] = quantize_snorm16((fv.px - center.x) * inv_x);
            qv.pos[1] = quantize_snorm16((fv.py - center.y) * inv_y);
            qv.pos[2] = quantize_snorm16((fv.pz - center.z) * inv_z);
            qv.normal[0] = quantize_snorm16(fv.nx);
            qv.normal[1] = quantize_snorm16(fv.ny);
            qv.normal[2] = quantize_snorm16(fv.nz);
            qv.uv[0] = quantize_unorm16_signed(fv.u);
            qv.uv[1] = quantize_unorm16_signed(fv.v);
            qv.tangent_sign = 1;
            mesh_out.vertices.push_back(qv);
        }

        auto serialized = render::MeshAsset::serialize(mesh_out);
        if (!serialized) {
            cgltf_free(data);
            return std::unexpected(serialized.error());
        }
        const std::string fname = gmesh.name ? (std::string(gmesh.name) + ".mesh")
                                             : ("mesh_" + std::to_string(mi) + ".mesh");
        const auto out_path = out_root / fname;
        if (!write_bytes(out_path, *serialized)) {
            cgltf_free(data);
            return make_error(ErrorCode::IoError, "failed to write .mesh file");
        }
        ++summary.meshes_exported;
        summary.output_files.push_back(out_path.string());
    }

    // 2. Export animations (.anim with compressed snorm16 quaternions)
    for (cgltf_size ai = 0; ai < data->animations_count; ++ai) {
        const cgltf_animation& ganim = data->animations[ai];
        anim::AnimationClip clip;
        clip.looping = true;
        clip.duration = 0.0f;

        for (cgltf_size ci = 0; ci < ganim.channels_count; ++ci) {
            const cgltf_animation_channel& ch = ganim.channels[ci];
            if (!ch.sampler || !ch.sampler->input || !ch.sampler->output) continue;
            const cgltf_accessor* in_acc = ch.sampler->input;
            const cgltf_accessor* out_acc = ch.sampler->output;
            const uint32_t bone_idx = ch.target_node ? static_cast<uint32_t>(ch.target_node - data->nodes) : 0u;

            anim::BoneTrack* track = nullptr;
            for (auto& existing : clip.tracks) {
                if (existing.bone_index == bone_idx) { track = &existing; break; }
            }
            if (!track) {
                clip.tracks.push_back(anim::BoneTrack{bone_idx, {}, {}});
                track = &clip.tracks.back();
            }

            const cgltf_size kcount = std::min(in_acc->count, out_acc->count);
            for (cgltf_size ki = 0; ki < kcount; ++ki) {
                float t = 0.0f;
                cgltf_accessor_read_float(in_acc, ki, &t, 1);
                clip.duration = std::max(clip.duration, t);
                if (ch.target_path == cgltf_animation_path_type_translation) {
                    float v[3]{0, 0, 0};
                    cgltf_accessor_read_float(out_acc, ki, v, 3);
                    track->translations.push_back(anim::Vec3Key{t, {v[0], v[1], v[2]}});
                } else if (ch.target_path == cgltf_animation_path_type_rotation) {
                    float q[4]{0, 0, 0, 1};
                    cgltf_accessor_read_float(out_acc, ki, q, 4);
                    const Quat nq = Quat{q[0], q[1], q[2], q[3]}.normalized();
                    track->rotations.push_back(anim::CompressedQuatKey{
                        t,
                        quantize_snorm16(nq.x),
                        quantize_snorm16(nq.y),
                        quantize_snorm16(nq.z),
                        quantize_snorm16(nq.w),
                    });
                }
            }
        }

        auto serialized = anim::AnimationClip::serialize(clip);
        if (!serialized) {
            cgltf_free(data);
            return std::unexpected(serialized.error());
        }
        const std::string fname = ganim.name ? (std::string(ganim.name) + ".anim")
                                             : ("anim_" + std::to_string(ai) + ".anim");
        const auto out_path = out_root / fname;
        if (!write_bytes(out_path, *serialized)) {
            cgltf_free(data);
            return make_error(ErrorCode::IoError, "failed to write .anim file");
        }
        ++summary.animations_exported;
        summary.output_files.push_back(out_path.string());
    }

    // 3. Export textures (.ktx2) from glTF images (stb_image PNG/JPEG/TGA) or material baseColor fallback
    const std::filesystem::path gltf_parent = std::filesystem::path(path_str).parent_path();
    std::vector<std::string> image_files(static_cast<size_t>(data->images_count));
    if (data->images_count > 0) {
        for (cgltf_size ii = 0; ii < data->images_count; ++ii) {
            const cgltf_image& img = data->images[ii];
            int w = 0, h = 0, comp = 0;
            stbi_uc* decoded = nullptr;
            if (img.buffer_view && img.buffer_view->buffer && img.buffer_view->buffer->data) {
                const auto* src = static_cast<const stbi_uc*>(img.buffer_view->buffer->data) + img.buffer_view->offset;
                decoded = stbi_load_from_memory(src, static_cast<int>(img.buffer_view->size), &w, &h, &comp, 4);
            } else if (img.uri) {
                const std::string uri_str(img.uri);
                if (uri_str.rfind("data:", 0) != 0) {
                    const auto img_path = gltf_parent / uri_str;
                    decoded = stbi_load(img_path.string().c_str(), &w, &h, &comp, 4);
                }
            }
            if (decoded && w > 0 && h > 0) {
                std::span<const uint8_t> rgba(decoded, size_t(w) * size_t(h) * 4);
                auto ktx = pack_rgba8_offline(
                    static_cast<uint32_t>(w), static_cast<uint32_t>(h), rgba, true, true, compression);
                stbi_image_free(decoded);
                if (!ktx) {
                    cgltf_free(data);
                    return std::unexpected(ktx.error());
                }
                const std::string fname = img.name ? (std::string(img.name) + ".ktx2")
                                                   : ("tex_" + std::to_string(ii) + ".ktx2");
                const auto out_path = out_root / fname;
                if (!write_bytes(out_path, *ktx)) {
                    cgltf_free(data);
                    return make_error(ErrorCode::IoError, "failed to write .ktx2 file");
                }
                image_files[static_cast<size_t>(ii)] = fname;
                ++summary.textures_exported;
                summary.output_files.push_back(out_path.string());
            } else if (decoded) {
                stbi_image_free(decoded);
            }
        }
    }
    std::vector<std::string> fallback_tex(static_cast<size_t>(data->materials_count));
    if (summary.textures_exported == 0 && data->materials_count > 0) {
        const uint32_t count = static_cast<uint32_t>(data->materials_count);
        for (uint32_t ti = 0; ti < count; ++ti) {
            uint8_t r = 200, g = 180, b = 160, a = 255;
            if (data->materials[ti].has_pbr_metallic_roughness) {
                const float* bc = data->materials[ti].pbr_metallic_roughness.base_color_factor;
                r = static_cast<uint8_t>(std::lround(std::clamp(bc[0], 0.0f, 1.0f) * 255.0f));
                g = static_cast<uint8_t>(std::lround(std::clamp(bc[1], 0.0f, 1.0f) * 255.0f));
                b = static_cast<uint8_t>(std::lround(std::clamp(bc[2], 0.0f, 1.0f) * 255.0f));
                a = static_cast<uint8_t>(std::lround(std::clamp(bc[3], 0.0f, 1.0f) * 255.0f));
            }
            constexpr uint32_t W = 16, H = 16;
            std::vector<uint8_t> rgba(W * H * 4);
            for (uint32_t i = 0; i < W * H; ++i) {
                rgba[i * 4 + 0] = r;
                rgba[i * 4 + 1] = g;
                rgba[i * 4 + 2] = b;
                rgba[i * 4 + 3] = a;
            }
            auto ktx = pack_rgba8_offline(W, H, rgba, true, true, compression);
            if (!ktx) {
                cgltf_free(data);
                return std::unexpected(ktx.error());
            }
            const std::string fname = "tex_" + std::to_string(ti) + ".ktx2";
            const auto out_path = out_root / fname;
            if (!write_bytes(out_path, *ktx)) {
                cgltf_free(data);
                return make_error(ErrorCode::IoError, "failed to write .ktx2 file");
            }
            fallback_tex[ti] = fname;
            ++summary.textures_exported;
            summary.output_files.push_back(out_path.string());
        }
    }

    // 4. Export PBR materials (.mat v2) with texture slots resolved from the exported KTX2 files.
    auto resolve_view = [&](const cgltf_texture_view& view) -> std::string {
        if (!view.texture || !view.texture->image) return {};
        const ptrdiff_t idx = view.texture->image - data->images;
        if (idx < 0 || static_cast<size_t>(idx) >= image_files.size()) return {};
        return image_files[static_cast<size_t>(idx)];
    };
    for (cgltf_size mi = 0; mi < data->materials_count; ++mi) {
        const cgltf_material& gm = data->materials[mi];
        MaterialAssetDoc doc;
        doc.name = gm.name ? std::string(gm.name) : ("Material_" + std::to_string(mi));
        if (gm.has_pbr_metallic_roughness) {
            for (int c = 0; c < 4; ++c) doc.base_color[c] = gm.pbr_metallic_roughness.base_color_factor[c];
            doc.roughness = gm.pbr_metallic_roughness.roughness_factor;
            doc.metallic = gm.pbr_metallic_roughness.metallic_factor;
            doc.albedo_ktx2_path = resolve_view(gm.pbr_metallic_roughness.base_color_texture);
            doc.metallic_roughness_ktx2_path =
                resolve_view(gm.pbr_metallic_roughness.metallic_roughness_texture);
        }
        if (doc.albedo_ktx2_path.empty() && mi < fallback_tex.size()) {
            doc.albedo_ktx2_path = fallback_tex[static_cast<size_t>(mi)];
        }
        doc.normal_ktx2_path = resolve_view(gm.normal_texture);
        doc.normal_scale = gm.normal_texture.scale > 0.0f ? gm.normal_texture.scale : 1.0f;
        doc.ao_ktx2_path = resolve_view(gm.occlusion_texture);

        auto serialized_mat = doc.serialize();
        if (!serialized_mat) {
            cgltf_free(data);
            return std::unexpected(serialized_mat.error());
        }
        std::string fname;
        fname.reserve(doc.name.size() + 4);
        for (char c : doc.name) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '-';
            fname.push_back(ok ? c : '_');
        }
        if (fname.empty()) fname = "mat_" + std::to_string(mi);
        fname += ".mat";
        const auto out_path = out_root / fname;
        if (!write_bytes(out_path, *serialized_mat)) {
            cgltf_free(data);
            return make_error(ErrorCode::IoError, "failed to write .mat file");
        }
        ++summary.materials_exported;
        summary.output_files.push_back(out_path.string());
    }

    cgltf_free(data);
    return summary;
}

} // namespace moonlite::forge
