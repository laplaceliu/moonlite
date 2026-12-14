#include "moonlite/render/forward_plus.hpp"

#include <algorithm>
#include <cstring>

namespace moonlite::render {

VoidResult ForwardPlusRenderer::initialize(rhi::RhiDevice& device) noexcept {
    gpu_transform_buf_ = device.create_buffer(rhi::BufferDesc{
        "SceneTransformStorage",
        64 * 1024,
        static_cast<uint32_t>(rhi::BufferUsage::Storage) | static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        {},
    });
    indirect_buf_ = device.create_buffer(rhi::BufferDesc{
        "GpuIndirectDraws",
        16 * 1024,
        static_cast<uint32_t>(rhi::BufferUsage::Indirect) | static_cast<uint32_t>(rhi::BufferUsage::Storage) |
            static_cast<uint32_t>(rhi::BufferUsage::CopyDst),
        {},
    });

    auto mk_pipe = [&](std::string label, bool compute, const char* src) -> Result<rhi::RhiPipelineHandle> {
        return device.create_pipeline_async(rhi::PipelineDesc{
            std::move(label), src, "vs_main", "fs_main", compute ? "cs_main" : "", compute, 0x0F, 0});
    };

    auto r1 = mk_pipe("DepthPrePass", false, "@vertex fn vs_main() -> @builtin(position) vec4<f32> { return vec4(0.0); }");
    auto r2 = mk_pipe("GpuCullCompute", true, "@compute @workgroup_size(64) fn cs_main() {}");
    auto r3 = mk_pipe("ClusterLightCull", true, "@compute @workgroup_size(64) fn cs_main() {}");
    auto r4 = mk_pipe("PbrIblForwardPlus", false, "@fragment fn fs_main() -> @location(0) vec4<f32> { return vec4(1.0); }");
    auto r5 = mk_pipe("PostAcesOverlay", false, "@fragment fn fs_main() -> @location(0) vec4<f32> { return vec4(1.0); }");

    if (!r1 || !r2 || !r3 || !r4 || !r5) {
        return make_error(ErrorCode::InternalError, "failed to warm up Forward+ pipelines");
    }
    depth_pipe_ = *r1;
    cull_pipe_ = *r2;
    cluster_light_pipe_ = *r3;
    pbr_forward_pipe_ = *r4;
    post_aces_pipe_ = *r5;
    return {};
}

void ForwardPlusRenderer::build_and_render(rhi::RhiDevice& device,
                                           rhi::RenderGraph& graph,
                                           EcsWorld& world,
                                           const TransformSystem& transforms,
                                           const CameraState& camera,
                                           std::span<const PointLight> lights,
                                           uint32_t width,
                                           uint32_t height) noexcept {
    last_stats_ = RenderFrameStats{};
    const auto tier = device.capabilities().recommended_tier;
    last_stats_.csm_cascades = (tier == rhi::QualityTier::High) ? 4 : (tier == rhi::QualityTier::Medium ? 3 : 2);
    last_stats_.gtao_enabled = (tier == rhi::QualityTier::High);
    last_stats_.bloom_enabled = (tier != rhi::QualityTier::Low);

    // Upload double-buffered transforms to Group 2 Storage Buffer
    const auto& front = transforms.front_buffer();
    if (!front.empty() && device.is_buffer_alive(gpu_transform_buf_)) {
        const size_t upload_bytes = std::min<size_t>(front.size() * sizeof(GpuTransformEntry), 64 * 1024);
        (void)device.write_buffer(gpu_transform_buf_, 0,
                                  std::as_bytes(std::span{front}).subspan(0, upload_bytes));
    }

    // Build indirect draw commands for visible MeshRenderers
    indirect_cmds_.clear();
    const Vec3 cam_dir = (camera.target - camera.position).normalized();
    uint32_t idx = 0;
    world.each<Transform, MeshRenderer>([&](EntityId /*id*/, Transform& t, MeshRenderer& mr) {
        if ((mr.flags & 1u) == 0u) return;
        const Vec3 to_obj = t.position - camera.position;
        if (Vec3::dot(to_obj, cam_dir) < -10.0f) {
            ++last_stats_.culled_instances;
            return;
        }
        indirect_cmds_.push_back(rhi::DrawIndexedIndirectCommand{36, 1, 0, 0, idx++});
        ++last_stats_.visible_instances;
    });

    last_stats_.active_lights = static_cast<uint32_t>(lights.size());

    // Build declarative RenderGraph (Clustered Forward+ + GPU-Driven)
    graph.reset();
    const auto depth_tex = graph.create_transient_texture({"DepthPrepass", width, height, rhi::TextureFormat::Depth32Float});
    const auto hiz_tex = graph.create_transient_texture({"HiZPyramid", width / 2, height / 2, rhi::TextureFormat::R32Uint});
    const auto cull_res = graph.create_transient_texture({"IndirectCullBuffer", 1, 1, rhi::TextureFormat::R32Uint});
    const auto cluster_res = graph.create_transient_texture({"LightClusterGrid", 16, 9, rhi::TextureFormat::R32Uint});
    const auto csm_tex = graph.create_transient_texture({"CsmShadowAtlas", 2048, 2048, rhi::TextureFormat::Depth32Float});
    const auto hdr_tex = graph.create_transient_texture({"HdrColor", width, height, rhi::TextureFormat::RGBA16Float});
    const auto backbuffer = graph.import_backbuffer("SwapchainBackbuffer", width, height);

    graph.add_pass("DepthPrePass", {}, {depth_tex}, [] {});
    graph.add_pass("HiZGenerate", {depth_tex}, {hiz_tex}, [] {});
    graph.add_pass("GpuFrustumOcclusionCull", {hiz_tex}, {cull_res}, [] {});
    graph.add_pass("ClusterLightCulling", {depth_tex}, {cluster_res}, [] {});
    graph.add_pass("CsmShadowPass", {}, {csm_tex}, [] {});
    graph.add_pass("PbrIblForwardPlus", {depth_tex, cull_res, cluster_res, csm_tex}, {hdr_tex}, [] {});
    graph.add_pass("PostProcessAcesAndUi", {hdr_tex}, {backbuffer}, [] {});

    const auto compiled = graph.compile(device);
    graph.execute(compiled);

    last_stats_.executed_passes = static_cast<uint32_t>(compiled.execution_order.size());
    last_stats_.culled_passes = compiled.culled_passes;
}

} // namespace moonlite::render
