#pragma once

#include "moonlite/rhi/rhi_device.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace moonlite::rhi {

using RgResourceId = uint32_t;

struct RgTextureDesc {
    std::string name;
    uint32_t width{1280};
    uint32_t height{720};
    TextureFormat format{TextureFormat::RGBA8Unorm};
    bool is_external_output{false};
};

struct RgPass {
    std::string name;
    std::vector<RgResourceId> reads;
    std::vector<RgResourceId> writes;
    std::function<void()> execute;
    bool culled{false};
};

struct RgCompileResult {
    std::vector<uint32_t> execution_order;
    uint32_t total_passes{0};
    uint32_t culled_passes{0};
    uint32_t transient_textures_allocated{0}; // After lifetime aliasing
    uint32_t logical_transient_textures{0};
};

struct RgPassTiming {
    std::string name;
    double cpu_ms{0.0};
};

// Declarative Render Graph:
// - Pass read/write dependency tracking
// - Automatic dead-pass culling (unreachable from backbuffer/external output)
// - Transient texture pool aliasing across non-overlapping pass lifetimes
class RenderGraph {
public:
    void reset() noexcept;

    RgResourceId create_transient_texture(RgTextureDesc desc) noexcept;
    RgResourceId import_backbuffer(std::string name, uint32_t width, uint32_t height) noexcept;

    uint32_t add_pass(std::string name,
                      std::vector<RgResourceId> reads,
                      std::vector<RgResourceId> writes,
                      std::function<void()> execute) noexcept;

    RgCompileResult compile(RhiDevice& device) noexcept;
    void execute(const RgCompileResult& compiled) noexcept;

    RhiTextureHandle resolved_texture(RgResourceId id) const noexcept {
        if (id < resource_to_texture_.size()) return resource_to_texture_[id];
        return {};
    }

    const std::vector<RgPass>& passes() const noexcept { return passes_; }
    const std::vector<RgPassTiming>& last_pass_timings() const noexcept { return last_pass_timings_; }

private:
    struct Lifetime {
        uint32_t first{UINT32_MAX};
        uint32_t last{0};
        bool used{false};
    };
    struct PoolSlot {
        uint32_t last_used_step;
        uint32_t width;
        uint32_t height;
        TextureFormat format;
        RhiTextureHandle tex;
    };

    std::vector<RgTextureDesc> resources_;
    std::vector<RgPass> passes_;
    std::vector<RhiTextureHandle> transient_pool_;
    std::vector<RhiTextureHandle> resource_to_texture_;
    std::vector<bool> scratch_needed_res_;
    std::vector<bool> scratch_pass_alive_;
    std::vector<Lifetime> scratch_lifetimes_;
    std::vector<PoolSlot> scratch_aliased_slots_;
    std::vector<RgPassTiming> last_pass_timings_;
};

} // namespace moonlite::rhi
