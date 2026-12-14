#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/script/resource_handle.hpp"

#include <cstdint>
#include <functional>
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

struct AdapterCapabilities {
    uint32_t max_bind_groups{4}; // Aligned to maxBindGroups = 4 (engine_design.md §3.2)
    uint32_t max_texture_dimension_2d{8192};
    uint64_t max_storage_buffer_binding_size{128ULL * 1024ULL * 1024ULL};
    bool supports_bc7{true};
    bool supports_astc{false};
    bool supports_etc2{true};
    bool supports_indirect_first_instance{true};
    QualityTier recommended_tier{QualityTier::High};

    CompressedFormat preferred_compressed_format() const noexcept {
        if (supports_bc7) return CompressedFormat::BC7;
        if (supports_astc) return CompressedFormat::ASTC;
        if (supports_etc2) return CompressedFormat::ETC2;
        return CompressedFormat::RGBA8;
    }
};

enum class TextureFormat : uint8_t {
    RGBA8Unorm = 0,
    RGBA16Float,
    BGRA8Unorm,
    Depth32Float,
    R32Uint,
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

struct BufferDesc {
    std::string label;
    uint64_t size{0};
    uint32_t usage{0};
    std::vector<std::byte> initial_data; // CPU-side copy retained for device.lost rebuild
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
};

struct PipelineDesc {
    std::string label;
    std::string wgsl_source;
    std::string vs_entry{"vs_main"};
    std::string fs_entry{"fs_main"};
    std::string cs_entry{};
    bool is_compute{false};
    uint32_t bind_group_mask{0x0F}; // Groups 0..3
    uint64_t state_hash{0};
};

struct RhiBufferHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct RhiTextureHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct RhiPipelineHandle {
    uint32_t id{0};
    explicit operator bool() const noexcept { return id != 0; }
};

struct DrawIndexedIndirectCommand {
    uint32_t index_count{0};
    uint32_t instance_count{0};
    uint32_t first_index{0};
    int32_t base_vertex{0};
    uint32_t first_instance{0};
};
static_assert(sizeof(DrawIndexedIndirectCommand) == 20);

struct RhiStats {
    uint32_t live_buffers{0};
    uint32_t live_textures{0};
    uint32_t live_pipelines{0};
    uint32_t device_generation{1};
    uint32_t rebuild_count{0};
    uint64_t draw_calls_this_frame{0};
};

// WebGPU-aligned RHI Device with CPU-side descriptor retention & transparent device.lost recovery.
class RhiDevice : public script::ResourceHandleTarget {
public:
    using GraphicsResetCallback = std::function<void(uint32_t new_generation)>;

    explicit RhiDevice(AdapterCapabilities caps = {}) noexcept : caps_(caps) {}

    RhiBufferHandle create_buffer(BufferDesc desc) noexcept;
    RhiTextureHandle create_texture(TextureDesc desc) noexcept;
    Result<RhiPipelineHandle> create_pipeline_async(PipelineDesc desc) noexcept;

    void destroy_buffer(RhiBufferHandle h) noexcept;
    void destroy_texture(RhiTextureHandle h) noexcept;

    VoidResult write_buffer(RhiBufferHandle h, uint64_t offset, std::span<const std::byte> data) noexcept;

    // Simulate / handle WebGPU device.lost: rebuilds all live buffers, textures, and pipelines
    // from retained CPU descriptors and fires onGraphicsReset.
    VoidResult handle_device_lost() noexcept;
    void set_on_graphics_reset(GraphicsResetCallback cb) noexcept { on_reset_ = std::move(cb); }

    bool is_buffer_alive(RhiBufferHandle h) const noexcept;
    bool is_texture_alive(RhiTextureHandle h) const noexcept;
    bool is_pipeline_ready(RhiPipelineHandle h) const noexcept;
    uint32_t resource_generation(RhiBufferHandle h) const noexcept;

    const AdapterCapabilities& capabilities() const noexcept { return caps_; }
    const RhiStats& stats() const noexcept { return stats_; }

    // script::ResourceHandleTarget (for texture/mesh handles exposed to Luau)
    void add_script_ref(uint32_t resource_id) noexcept override;
    void release_script_ref(uint32_t resource_id) noexcept override;
    void explicit_destroy(uint32_t resource_id) noexcept override;
    bool is_alive(uint32_t resource_id) const noexcept override;

private:
    struct BufferSlot {
        BufferDesc desc;
        bool alive{false};
        uint32_t device_gen{0};
        uint32_t script_refs{0};
    };
    struct TextureSlot {
        TextureDesc desc;
        bool alive{false};
        uint32_t device_gen{0};
        uint32_t script_refs{0};
    };
    struct PipelineSlot {
        PipelineDesc desc;
        bool ready{false};
        uint32_t device_gen{0};
    };

    AdapterCapabilities caps_;
    std::vector<BufferSlot> buffers_{BufferSlot{}};
    std::vector<TextureSlot> textures_{TextureSlot{}};
    std::vector<PipelineSlot> pipelines_{PipelineSlot{}};
    GraphicsResetCallback on_reset_;
    RhiStats stats_{};
};

} // namespace moonlite::rhi
