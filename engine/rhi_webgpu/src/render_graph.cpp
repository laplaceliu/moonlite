#include "moonlite/rhi/render_graph.hpp"

#include <algorithm>
#include <queue>

namespace moonlite::rhi {

void RenderGraph::reset() noexcept {
    resources_.clear();
    passes_.clear();
}

RgResourceId RenderGraph::create_transient_texture(RgTextureDesc desc) noexcept {
    desc.is_external_output = false;
    const RgResourceId id = static_cast<RgResourceId>(resources_.size());
    resources_.push_back(std::move(desc));
    return id;
}

RgResourceId RenderGraph::import_backbuffer(std::string name, uint32_t width, uint32_t height) noexcept {
    RgTextureDesc desc;
    desc.name = std::move(name);
    desc.width = width;
    desc.height = height;
    desc.format = TextureFormat::BGRA8Unorm;
    desc.is_external_output = true;
    const RgResourceId id = static_cast<RgResourceId>(resources_.size());
    resources_.push_back(std::move(desc));
    return id;
}

uint32_t RenderGraph::add_pass(std::string name,
                               std::vector<RgResourceId> reads,
                               std::vector<RgResourceId> writes,
                               std::function<void()> execute) noexcept {
    const uint32_t id = static_cast<uint32_t>(passes_.size());
    passes_.push_back(RgPass{std::move(name), std::move(reads), std::move(writes), std::move(execute), false});
    return id;
}

RgCompileResult RenderGraph::compile(RhiDevice& device) noexcept {
    RgCompileResult res;
    res.total_passes = static_cast<uint32_t>(passes_.size());
    if (passes_.empty()) return res;

    // Backward reachability from external outputs (dead-pass culling)
    std::vector<bool> needed_res(resources_.size(), false);
    for (size_t i = 0; i < resources_.size(); ++i) {
        if (resources_[i].is_external_output) needed_res[i] = true;
    }

    std::vector<bool> pass_alive(passes_.size(), false);
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t p = passes_.size(); p-- > 0;) {
            if (pass_alive[p]) continue;
            bool writes_needed = false;
            for (RgResourceId w : passes_[p].writes) {
                if (w < needed_res.size() && needed_res[w]) {
                    writes_needed = true;
                    break;
                }
            }
            if (writes_needed) {
                pass_alive[p] = true;
                for (RgResourceId r : passes_[p].reads) {
                    if (r < needed_res.size()) needed_res[r] = true;
                }
                changed = true;
            }
        }
    }

    for (size_t p = 0; p < passes_.size(); ++p) {
        passes_[p].culled = !pass_alive[p];
        if (passes_[p].culled) {
            ++res.culled_passes;
        } else {
            res.execution_order.push_back(static_cast<uint32_t>(p));
        }
    }

    // Transient texture aliasing across non-overlapping lifetimes
    struct Lifetime {
        uint32_t first{UINT32_MAX};
        uint32_t last{0};
        bool used{false};
    };
    std::vector<Lifetime> lifetimes(resources_.size());
    for (uint32_t step = 0; step < res.execution_order.size(); ++step) {
        const RgPass& pass = passes_[res.execution_order[step]];
        for (RgResourceId r : pass.reads) {
            if (r < resources_.size() && !resources_[r].is_external_output) {
                lifetimes[r].first = std::min(lifetimes[r].first, step);
                lifetimes[r].last = std::max(lifetimes[r].last, step);
                lifetimes[r].used = true;
            }
        }
        for (RgResourceId w : pass.writes) {
            if (w < resources_.size() && !resources_[w].is_external_output) {
                lifetimes[w].first = std::min(lifetimes[w].first, step);
                lifetimes[w].last = std::max(lifetimes[w].last, step);
                lifetimes[w].used = true;
            }
        }
    }

    struct PoolSlot {
        uint32_t last_used_step;
        uint32_t width;
        uint32_t height;
        TextureFormat format;
    };
    std::vector<PoolSlot> aliased_slots;
    for (size_t r = 0; r < resources_.size(); ++r) {
        if (!lifetimes[r].used) continue;
        ++res.logical_transient_textures;
        bool reused = false;
        for (auto& slot : aliased_slots) {
            if (slot.last_used_step < lifetimes[r].first &&
                slot.width == resources_[r].width &&
                slot.height == resources_[r].height &&
                slot.format == resources_[r].format) {
                slot.last_used_step = lifetimes[r].last;
                reused = true;
                break;
            }
        }
        if (!reused) {
            aliased_slots.push_back(PoolSlot{
                lifetimes[r].last, resources_[r].width, resources_[r].height, resources_[r].format});
            if (transient_pool_.size() < aliased_slots.size()) {
                const bool allow_storage = (resources_[r].format == TextureFormat::R32Uint);
                transient_pool_.push_back(device.create_texture(TextureDesc{
                    resources_[r].name, resources_[r].width, resources_[r].height, 1, 1,
                    resources_[r].format, true, allow_storage, false, false}));
            }
        }
    }
    res.transient_textures_allocated = static_cast<uint32_t>(aliased_slots.size());
    return res;
}

void RenderGraph::execute(const RgCompileResult& compiled) noexcept {
    for (uint32_t idx : compiled.execution_order) {
        if (idx < passes_.size() && !passes_[idx].culled && passes_[idx].execute) {
            passes_[idx].execute();
        }
    }
}

} // namespace moonlite::rhi
