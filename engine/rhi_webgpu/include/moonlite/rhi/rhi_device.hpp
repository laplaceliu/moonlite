#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/platform/platform_host.hpp"
#include "moonlite/script/resource_handle.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace moonlite::rhi {

enum class QualityTier : uint8_t {
    Low = 0,
    Medium = 1,
    High = 2,
};

enum class CompressedFormat : uint8_t {
    RGBA8 = 0,
    ETC2,
    ASTC,
    BC7,
};

enum class GraphicsBackend : uint8_t {
    None = 0,
    WebGPU = 1,
    WebGL2 = 2,
};

enum class BackendPreference : uint8_t {
    Auto = 0,       // Prefer WebGPU, automatically fall back to WebGL2 if unavailable
    WebGPUOnly = 1,
    WebGL2Only = 2,
};

struct AdapterCapabilities {
    GraphicsBackend backend{GraphicsBackend::None};
    uint32_t max_bind_groups{4}; // Aligned to maxBindGroups = 4 (engine_design.md §3.2)
    uint32_t max_texture_dimension_2d{8192};
    uint64_t max_storage_buffer_binding_size{128ULL * 1024ULL * 1024ULL};
    uint32_t max_uniform_block_size{65536};
    uint32_t max_texture_image_units{16};
    bool supports_bc7{true};
    bool supports_astc{false};
    bool supports_etc2{true};
    bool supports_indirect_first_instance{true};
    bool supports_compute{true};
    bool supports_storage_buffers{true};
    bool supports_indirect_draw{true};
    bool supports_color_buffer_float{true};
    bool supports_r32uint_render_target{true};
    // True when the adapter is a CPU software rasterizer (SwiftShader, lavapipe/llvmpipe,
    // WARP, ...). Renderers use this to select a drastically lighter pipeline: software
    // rasterization is fill-rate bound and cannot sustain the full-quality post/shadow stack.
    bool software_adapter{false};
    QualityTier recommended_tier{QualityTier::High};
    std::string adapter_name{"NullAdapter"};

    bool is_software_adapter() const noexcept { return software_adapter; }
    bool is_webgl2() const noexcept { return backend == GraphicsBackend::WebGL2; }

    CompressedFormat preferred_compressed_format() const noexcept {
        if (supports_bc7) return CompressedFormat::BC7;
        if (supports_astc) return CompressedFormat::ASTC;
        if (supports_etc2) return CompressedFormat::ETC2;
        return CompressedFormat::RGBA8;
    }

    float resolution_scale() const noexcept {
        if (software_adapter) return 0.20f;
        switch (recommended_tier) {
        case QualityTier::High: return 1.0f;
        case QualityTier::Medium: return 0.85f;
        case QualityTier::Low: return 0.70f;
        }
        return 1.0f;
    }
};

enum class TextureFormat : uint8_t {
    RGBA8Unorm = 0,
    RGBA16Float,
    BGRA8Unorm,
    Depth32Float,
    R32Uint,
    R32Float,
    RGBA32Float,
    BC7RGBAUnorm,
    ETC2RGBA8Unorm,
    ASTC4x4Unorm,
};

enum class BufferUsage : uint32_t {
    Vertex = 1u << 0,
    Index = 1u << 1,
    Uniform = 1u << 2,
    Storage = 1u << 3,
    Indirect = 1u << 4,
    CopyDst = 1u << 5,
    CopySrc = 1u << 6,
};

enum class BindingKind : uint8_t {
    UniformBuffer = 0,
    StorageBuffer = 1,
    ReadOnlyStorageBuffer = 2,
    Sampler = 3,
    Texture2D = 4,
    ComparisonSampler = 5,
    Texture2DDepth = 6,
    Texture2DUint = 7,
    Texture2DUnfilterableFloat = 8,
};

enum class ShaderVisibility : uint32_t {
    Vertex = 1u << 0,
    Fragment = 1u << 1,
    Compute = 1u << 2,
    All = 0x7u,
};

enum class VertexAttribFormat : uint8_t {
    Float32x2 = 0,
    Float32x3 = 1,
    Float32x4 = 2,
};

struct VertexAttributeDesc {
    VertexAttribFormat format{VertexAttribFormat::Float32x3};
    uint64_t offset{0};
    uint32_t shader_location{0};
};

struct VertexBufferLayoutDesc {
    uint64_t array_stride{0};
    std::vector<VertexAttributeDesc> attributes;
};

struct BindGroupLayoutEntryDesc {
    uint32_t binding{0};
    uint32_t visibility{static_cast<uint32_t>(ShaderVisibility::All)};
    BindingKind kind{BindingKind::UniformBuffer};
    uint64_t min_binding_size{0};
};

struct BindGroupLayoutDesc {
    std::string label;
    std::vector<BindGroupLayoutEntryDesc> entries;
};

struct BufferDesc {
    std::string label;
    uint64_t size{0};
    uint32_t usage{0};
    std::vector<std::byte> initial_data; // CPU-side copy retained for device.lost rebuild when retain_cpu_copy=true
    bool retain_cpu_copy{true};
};

struct TextureDesc {
    std::string label;
    uint32_t width{1};
    uint32_t height{1};
    uint32_t mip_levels{1};
    uint32_t sample_count{1};
    TextureFormat format{TextureFormat::RGBA8Unorm};
    bool render_attachment{false};
    bool storage_binding{false};
    bool copy_src{false};
    bool copy_dst{false};
};

struct SamplerDesc {
    std::string label{"LinearSampler"};
    bool comparison{false};
    bool clamp_to_edge{false};
    bool linear{true};
};

struct RhiBufferHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct RhiTextureHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct RhiSamplerHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct RhiBindGroupLayoutHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct RhiBindGroupHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct RhiPipelineHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct BindGroupEntryDesc {
    uint32_t binding{0};
    RhiBufferHandle buffer{};
    uint64_t offset{0};
    uint64_t size{0}; // 0 => whole buffer
    RhiTextureHandle texture{};
    RhiSamplerHandle sampler{};
};

struct BindGroupDesc {
    std::string label;
    RhiBindGroupLayoutHandle layout{};
    std::vector<BindGroupEntryDesc> entries;
};

struct PipelineDesc {
    std::string label;
    std::string wgsl_source;
    std::string vs_entry{"vs_main"};
    std::string fs_entry{"fs_main"};
    std::string cs_entry{"cs_main"};
    bool is_compute{false};
    uint32_t bind_group_mask{0x0F}; // Groups 0..3
    uint64_t state_hash{0};
    std::vector<RhiBindGroupLayoutHandle> bind_group_layouts;
    std::vector<VertexBufferLayoutDesc> vertex_layouts;
    TextureFormat color_format{TextureFormat::RGBA8Unorm};
    bool has_depth{false};
    TextureFormat depth_format{TextureFormat::Depth32Float};
    bool depth_write{true};
    bool cull_back{false};
    bool depth_only{false};
    bool alpha_blend{false};
    bool cull_front{false};
    bool additive_blend{false};
    // Optional GLSL ES 3.00 shader sources used when the active backend is WebGL2.
    std::string glsl_vs_source{};
    std::string glsl_fs_source{};
};

struct DrawIndexedIndirectCommand {
    uint32_t index_count{0};
    uint32_t instance_count{0};
    uint32_t first_index{0};
    int32_t base_vertex{0};
    uint32_t first_instance{0};
};
static_assert(sizeof(DrawIndexedIndirectCommand) == 20);

struct RenderPassSubmitDesc {
    RhiPipelineHandle pipeline{};
    std::vector<RhiBindGroupHandle> bind_groups;
    RhiBufferHandle vertex_buffer{};
    RhiBufferHandle index_buffer{};
    RhiBufferHandle indirect_buffer{};
    uint64_t indirect_offset{0};
    uint32_t index_count{0};
    uint32_t instance_count{1};
    uint32_t first_instance{0};
    RhiTextureHandle color_target{}; // empty => active WGPUSurface swapchain texture (unless depth_only)
    RhiTextureHandle depth_target{};
    bool depth_only{false};
    bool clear_color{true};
    float clear_rgba[4]{0.05f, 0.07f, 0.11f, 1.0f};
    bool clear_depth{true};
    uint32_t viewport_x{0};
    uint32_t viewport_y{0};
    uint32_t viewport_width{0};  // 0 => full target
    uint32_t viewport_height{0}; // 0 => full target
};

struct RhiStats {
    uint32_t live_buffers{0};
    uint32_t live_textures{0};
    uint32_t live_pipelines{0};
    uint32_t pending_async_pipelines{0};
    uint32_t device_generation{1};
    uint32_t rebuild_count{0};
    uint64_t draw_calls_this_frame{0};
    uint64_t compute_dispatches_this_frame{0};
    double compute_pass_ms{0.0};
    double render_pass_ms{0.0};
    bool webgpu_active{false};
    bool webgl2_active{false};
    GraphicsBackend active_backend{GraphicsBackend::None};
};

// WebGPU-aligned RHI Device backed by real webgpu.h (wgpu-native / emdawnwebgpu)
// or WebGL2 fallback (GLES 3.00 on Emscripten)
// with CPU-side descriptor retention & transparent device.lost recovery.
class RhiDevice : public script::ResourceHandleTarget {
public:
    using GraphicsResetCallback = std::function<void(uint32_t new_generation)>;

    explicit RhiDevice(AdapterCapabilities caps = {}) noexcept;
    ~RhiDevice() noexcept override;

    RhiDevice(const RhiDevice&) = delete;
    RhiDevice& operator=(const RhiDevice&) = delete;

    // Synchronous WebGPU initialization (wgpu-native headless or SDL3 surface)
    VoidResult initialize_webgpu(const platform::NativeSurfaceDesc& surface = {}) noexcept;
    // Synchronous WebGL2 initialization (Emscripten canvas / OffscreenCanvas)
    VoidResult initialize_webgl2(const platform::NativeSurfaceDesc& surface = {}) noexcept;
    // Non-Asyncify TaskGraph async initialization (for Emscripten rAF / Web)
    // Probes WebGPU first (unless preference == WebGL2Only) and falls back to WebGL2.
    void register_async_init(TaskGraph& tg, const platform::NativeSurfaceDesc& surface = {},
                             BackendPreference preference = BackendPreference::Auto) noexcept;
    VoidResult configure_surface(uint32_t width, uint32_t height) noexcept;
    void shutdown_webgpu() noexcept;
    void shutdown_webgl2() noexcept;
    bool has_webgpu_device() const noexcept;
    bool has_webgl2_device() const noexcept;
    bool has_graphics_device() const noexcept { return has_webgpu_device() || has_webgl2_device(); }
    GraphicsBackend active_backend() const noexcept { return stats_.active_backend; }
    TextureFormat surface_format() const noexcept;

    RhiBufferHandle create_buffer(BufferDesc desc) noexcept;
    RhiTextureHandle create_texture(TextureDesc desc) noexcept;
    RhiSamplerHandle create_sampler(SamplerDesc desc) noexcept;
    RhiSamplerHandle create_sampler(std::string label = "LinearSampler") noexcept {
        return create_sampler(SamplerDesc{std::move(label), false, false, true});
    }
    RhiBindGroupLayoutHandle create_bind_group_layout(BindGroupLayoutDesc desc) noexcept;
    RhiBindGroupHandle create_bind_group(BindGroupDesc desc) noexcept;
    Result<RhiPipelineHandle> create_pipeline_async(PipelineDesc desc, bool wait_ready = true) noexcept;
    void poll_async_pipelines() noexcept;

    void destroy_buffer(RhiBufferHandle h) noexcept;
    void destroy_texture(RhiTextureHandle h) noexcept;
    void destroy_bind_group(RhiBindGroupHandle h) noexcept;

    VoidResult write_buffer(RhiBufferHandle h, uint64_t offset, std::span<const std::byte> data) noexcept;
    VoidResult write_texture_rgba8(RhiTextureHandle h, uint32_t width, uint32_t height,
                                   std::span<const uint8_t> rgba) noexcept;
    VoidResult write_texture_rgba32f(RhiTextureHandle h, uint32_t width, uint32_t height,
                                     std::span<const float> rgba) noexcept;
    VoidResult write_texture_r32f(RhiTextureHandle h, uint32_t width, uint32_t height,
                                  std::span<const float> r) noexcept;
    VoidResult write_texture_mip_rgba8(RhiTextureHandle h, uint32_t mip_level,
                                       uint32_t width, uint32_t height,
                                       std::span<const uint8_t> rgba) noexcept;
    // Uploads hardware-compressed block data (BC7/ETC2/ASTC 4x4, 16 bytes per block).
    VoidResult write_texture_mip_compressed(RhiTextureHandle h, uint32_t mip_level,
                                            uint32_t width, uint32_t height, TextureFormat format,
                                            std::span<const uint8_t> blocks) noexcept;

    VoidResult submit_compute_pass(RhiPipelineHandle compute_pipe,
                                   std::span<const RhiBindGroupHandle> bind_groups,
                                   uint32_t gx, uint32_t gy, uint32_t gz) noexcept;
    VoidResult submit_render_pass(const RenderPassSubmitDesc& desc) noexcept;
    VoidResult copy_texture(RhiTextureHandle dst, RhiTextureHandle src) noexcept;
    // Batching: while active, render/compute passes and texture copies are recorded into a
    // single command encoder and submitted once on end_command_batch() (one queue submit per frame).
    void begin_command_batch() noexcept;
    void end_command_batch() noexcept;
    bool command_batch_active() const noexcept;
    VoidResult present_surface() noexcept;

    // GPU readback (for compute verification & headless pixel/picking assertions)
    Result<std::vector<uint8_t>> readback_buffer(RhiBufferHandle h, uint64_t offset, uint64_t size) noexcept;
    Result<std::vector<uint8_t>> readback_texture_rgba8(RhiTextureHandle h) noexcept;
    Result<std::vector<uint8_t>> readback_texture_bytes(RhiTextureHandle h, uint32_t bytes_per_pixel) noexcept;
    // Reads back a rectangular region (x, y, width, height) with rows tightly packed as
    // width * bytes_per_pixel bytes. Used by GPU object-id rectangle selecting.
    Result<std::vector<uint8_t>> readback_texture_region(RhiTextureHandle h, uint32_t x, uint32_t y,
                                                         uint32_t width, uint32_t height,
                                                         uint32_t bytes_per_pixel) noexcept;

    // Simulate / handle WebGPU device.lost: rebuilds all live buffers, textures, bind groups,
    // and pipelines from retained CPU descriptors and fires onGraphicsReset.
    VoidResult handle_device_lost() noexcept;
    void set_on_graphics_reset(GraphicsResetCallback cb) noexcept { on_reset_ = std::move(cb); }

    bool is_buffer_alive(RhiBufferHandle h) const noexcept;
    bool is_texture_alive(RhiTextureHandle h) const noexcept;
    bool is_pipeline_ready(RhiPipelineHandle h) const noexcept;

    // WebGPU validation errors reported since device creation. wgpu still hands back non-null
    // (but invalid) pipeline objects for a shader that fails to compile, so callers that rebuild
    // pipelines at runtime use this counter to detect a bad shader and roll back.
    uint64_t uncaptured_error_count() const noexcept { return uncaptured_errors_.load(std::memory_order_relaxed); }
    void note_uncaptured_error() noexcept { uncaptured_errors_.fetch_add(1, std::memory_order_relaxed); }
    uint32_t resource_generation(RhiBufferHandle h) const noexcept;

    const AdapterCapabilities& capabilities() const noexcept { return caps_; }
    const RhiStats& stats() const noexcept { return stats_; }
    void reset_frame_counters() noexcept {
        stats_.draw_calls_this_frame = 0;
        stats_.compute_dispatches_this_frame = 0;
        stats_.compute_pass_ms = 0.0;
        stats_.render_pass_ms = 0.0;
    }

    // script::ResourceHandleTarget
    void add_script_ref(uint32_t resource_id) noexcept override;
    void release_script_ref(uint32_t resource_id) noexcept override;
    void explicit_destroy(uint32_t resource_id) noexcept override;
    bool is_alive(uint32_t resource_id) const noexcept override;

    struct WebGpuBackend;
    struct WebGl2Backend;

private:
    struct BufferSlot {
        BufferDesc desc;
        bool alive{false};
        uint32_t device_gen{0};
        uint32_t script_refs{0};
    };
    struct PendingTextureWrite {
        uint32_t mip_level{0};
        uint32_t width{0};
        uint32_t height{0};
        uint32_t bytes_per_row{0};
        uint32_t rows_per_image{0};
        std::vector<uint8_t> rgba;
    };
    struct TextureSlot {
        TextureDesc desc;
        bool alive{false};
        uint32_t device_gen{0};
        uint32_t script_refs{0};
        std::vector<PendingTextureWrite> pending_writes;
    };
    struct SamplerSlot {
        SamplerDesc desc;
        bool alive{false};
        uint32_t device_gen{0};
    };
    struct BindGroupLayoutSlot {
        BindGroupLayoutDesc desc;
        bool alive{false};
        uint32_t device_gen{0};
    };
    struct BindGroupSlot {
        BindGroupDesc desc;
        bool alive{false};
        uint32_t device_gen{0};
    };
    struct PipelineSlot {
        PipelineDesc desc;
        bool ready{false};
        uint32_t device_gen{0};
    };

    void create_backend_buffer(uint32_t slot_idx) noexcept;
    void create_backend_texture(uint32_t slot_idx) noexcept;
    void create_backend_sampler(uint32_t slot_idx) noexcept;
    void create_backend_bgl(uint32_t slot_idx) noexcept;
    void create_backend_bg(uint32_t slot_idx) noexcept;
    void create_backend_pipeline(uint32_t slot_idx, bool wait_ready = true) noexcept;

    AdapterCapabilities caps_;
    std::vector<BufferSlot> buffers_{BufferSlot{}};
    std::vector<TextureSlot> textures_{TextureSlot{}};
    std::vector<SamplerSlot> samplers_{SamplerSlot{}};
    std::vector<BindGroupLayoutSlot> bgls_{BindGroupLayoutSlot{}};
    std::vector<BindGroupSlot> bgs_{BindGroupSlot{}};
    std::vector<PipelineSlot> pipelines_{PipelineSlot{}};
    std::vector<uint32_t> free_buffers_;
    std::vector<uint32_t> free_textures_;
    std::vector<uint32_t> free_bgs_;
    GraphicsResetCallback on_reset_;
    std::atomic<uint64_t> uncaptured_errors_{0};
    RhiStats stats_{};
    std::unique_ptr<WebGpuBackend> gpu_;
    std::unique_ptr<WebGl2Backend> gl2_;
};

// Time-sliced GPU upload queue enforcing a per-frame upload time budget (engine_design.md §4.4)
class RhiUploadQueue {
public:
    struct UploadTask {
        std::function<void(RhiDevice&)> work;
    };

    void enqueue(std::function<void(RhiDevice&)> work) noexcept;
    uint32_t flush_budget(RhiDevice& device, double budget_ms = 2.0) noexcept;
    size_t pending_count() const noexcept { return pending_.size(); }

private:
    std::vector<UploadTask> pending_;
};

} // namespace moonlite::rhi
