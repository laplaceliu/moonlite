#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/render/forward_plus.hpp"
#include "moonlite/rhi/rhi_device.hpp"

#include <cstdint>

namespace moonlite::lunar_loom {

// Fullscreen procedural HDR backdrop for LUNAR LOOM:
// eclipse corona, star fields, drifting nebula, aurora curtains and jagged horizon ridges.
class LunarSkyPass {
public:
    VoidResult initialize(rhi::RhiDevice& device) noexcept;

    // Clears & fills the HDR target with the procedural sky before scene geometry is drawn.
    bool render(rhi::RhiDevice& device,
                rhi::RhiTextureHandle hdr_target,
                const render::CameraState& camera,
                uint32_t width,
                uint32_t height,
                float time_sec,
                float energy_pulse,
                float flash) noexcept;

    bool ready(const rhi::RhiDevice& device) const noexcept;

private:
    rhi::RhiBufferHandle ubo_{};
    rhi::RhiBindGroupLayoutHandle bgl_{};
    rhi::RhiBindGroupHandle bg_{};
    rhi::RhiPipelineHandle pipe_{};
    bool initialized_{false};
};

} // namespace moonlite::lunar_loom
