#pragma once

#include "moonlite/rhi/rhi_device.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#include <emscripten/html5.h>
#endif

namespace moonlite::rhi {

#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)

struct RhiDevice::WebGl2Backend {
    struct GlBuffer {
        GLuint id{0};
        GLenum target{GL_ARRAY_BUFFER};
        uint64_t size{0};
    };

    struct GlTexture {
        GLuint id{0};
        GLenum internal_format{GL_RGBA8};
        GLenum format{GL_RGBA};
        GLenum type{GL_UNSIGNED_BYTE};
        uint32_t width{1};
        uint32_t height{1};
        uint32_t mip_levels{1};
        bool is_compressed{false};
        bool is_depth{false};
        bool is_integer{false};
        bool is_float_unfilterable{false};
    };

    struct GlSampler {
        GLuint id{0};
    };

    struct GlSamplerBinding {
        GLint location{-1};
        uint32_t group{0};
        uint32_t binding{0};
        uint32_t tex_unit{0};
    };

    struct GlPipeline {
        GLuint program{0};
        GLint first_instance_loc{-1};
        std::vector<GlSamplerBinding> samplers;
        std::vector<VertexBufferLayoutDesc> vertex_layouts;
        bool has_depth{false};
        bool depth_write{true};
        bool cull_back{false};
        bool cull_front{false};
        bool depth_only{false};
        bool alpha_blend{false};
        bool additive_blend{false};
        bool valid{false};
    };

    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx{0};
    std::string canvas_selector{"#canvas"};
    platform::NativeSurfaceDesc last_surface_desc{};
    uint32_t surface_width{1280};
    uint32_t surface_height{720};
    bool surface_configured{false};
    bool context_lost{false};
    RhiDevice* owner{nullptr};

    GLuint empty_vao{0};
    GLuint copy_fbo{0};
    GLuint read_fbo{0};

    std::vector<GlBuffer> buffers{GlBuffer{}};
    std::vector<GlTexture> textures{GlTexture{}};
    std::vector<GlSampler> samplers{GlSampler{}};
    std::vector<GlPipeline> pipes{GlPipeline{}};

    // Key: (uint64_t(color_tex_id) << 32) | depth_tex_id
    std::unordered_map<uint64_t, GLuint> fbo_cache;
    // Key: (uint64_t(pipe_id) << 40) | (uint64_t(vb_id) << 20) | ib_id
    std::unordered_map<uint64_t, GLuint> vao_cache;

    void release_device_objects() noexcept;
    ~WebGl2Backend() noexcept;

    VoidResult configure_surface(const AdapterCapabilities& caps, uint32_t width, uint32_t height) noexcept;
    void create_buffer(uint32_t idx, BufferDesc& desc) noexcept;
    void destroy_buffer(uint32_t idx) noexcept;
    void write_buffer(uint32_t idx, uint64_t offset, std::span<const std::byte> data) noexcept;

    void create_texture(uint32_t idx, const AdapterCapabilities& caps, const TextureDesc& desc,
                        std::vector<PendingTextureWrite>& pending) noexcept;
    void destroy_texture(uint32_t idx) noexcept;
    void write_texture_rgba8(uint32_t idx, uint32_t mip_level, uint32_t width, uint32_t height,
                             std::span<const uint8_t> rgba) noexcept;
    void write_texture_float(uint32_t idx, uint32_t width, uint32_t height, bool is_rgba,
                             std::span<const float> data) noexcept;
    void write_texture_compressed(uint32_t idx, uint32_t mip_level, uint32_t width, uint32_t height,
                                  TextureFormat fmt, std::span<const uint8_t> blocks) noexcept;

    void create_sampler(uint32_t idx, const SamplerDesc& desc) noexcept;
    void create_pipeline(uint32_t idx, const PipelineDesc& desc, bool& out_ready, RhiDevice& dev) noexcept;
    void copy_texture(uint32_t dst_idx, uint32_t src_idx) noexcept;
    VoidResult submit_render_pass(const RenderPassSubmitDesc& desc,
                                    const std::vector<BindGroupSlot>& bgs) noexcept;
    Result<std::vector<uint8_t>> readback_texture_region(uint32_t idx, uint32_t x, uint32_t y,
                                                         uint32_t w, uint32_t h, uint32_t bpp) noexcept;
    void present_surface() noexcept;
};

#else

struct RhiDevice::WebGl2Backend {};

#endif

} // namespace moonlite::rhi
