#include "moonlite/rhi/render_graph.hpp"

#include <algorithm>
#include <chrono>
#include <queue>

namespace moonlite::rhi {

void RenderGraph::reset() noexcept {
    resources_.clear();
    passes_.clear();
    last_pass_timings_.clear();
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

    // Backward reachability from external outputs (dead-pass culling) using reusable scratch vectors
    scratch_needed_res_.assign(resources_.size(), false);
    for (size_t i = 0; i < resources_.size(); ++i) {
        if (resources_[i].is_external_output) scratch_needed_res_[i] = true;
    }

    scratch_pass_alive_.assign(passes_.size(), false);
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t p = passes_.size(); p-- > 0;) {
            if (scratch_pass_alive_[p]) continue;
            bool writes_needed = false;
            for (RgResourceId w : passes_[p].writes) {
                if (w < scratch_needed_res_.size() && scratch_needed_res_[w]) {
                    writes_needed = true;
                    break;
                }
            }
            if (writes_needed) {
                scratch_pass_alive_[p] = true;
                for (RgResourceId r : passes_[p].reads) {
                    if (r < scratch_needed_res_.size()) scratch_needed_res_[r] = true;
                }
                changed = true;
            }
        }
    }

    for (size_t p = 0; p < passes_.size(); ++p) {
        passes_[p].culled = !scratch_pass_alive_[p];
        if (passes_[p].culled) {
            ++res.culled_passes;
        } else {
            res.execution_order.push_back(static_cast<uint32_t>(p));
        }
    }

    // Transient texture aliasing across non-overlapping lifetimes
    scratch_lifetimes_.assign(resources_.size(), Lifetime{});
    for (uint32_t step = 0; step < res.execution_order.size(); ++step) {
        const RgPass& pass = passes_[res.execution_order[step]];
        for (RgResourceId r : pass.reads) {
            if (r < resources_.size() && !resources_[r].is_external_output) {
                scratch_lifetimes_[r].first = std::min(scratch_lifetimes_[r].first, step);
                scratch_lifetimes_[r].last = std::max(scratch_lifetimes_[r].last, step);
                scratch_lifetimes_[r].used = true;
            }
        }
        for (RgResourceId w : pass.writes) {
            if (w < resources_.size() && !resources_[w].is_external_output) {
                scratch_lifetimes_[w].first = std::min(scratch_lifetimes_[w].first, step);
                scratch_lifetimes_[w].last = std::max(scratch_lifetimes_[w].last, step);
                scratch_lifetimes_[w].used = true;
            }
        }
    }

    scratch_aliased_slots_.clear();
    resource_to_texture_.assign(resources_.size(), RhiTextureHandle{});
    for (size_t r = 0; r < resources_.size(); ++r) {
        if (!scratch_lifetimes_[r].used) continue;
        ++res.logical_transient_textures;
        bool reused = false;
        for (auto& slot : scratch_aliased_slots_) {
            if (slot.last_used_step < scratch_lifetimes_[r].first &&
                slot.width == resources_[r].width &&
                slot.height == resources_[r].height &&
                slot.format == resources_[r].format) {
                slot.last_used_step = scratch_lifetimes_[r].last;
                resource_to_texture_[r] = slot.tex;
                reused = true;
                break;
            }
        }
        if (!reused) {
            const size_t slot_idx = scratch_aliased_slots_.size();
            if (transient_pool_.size() <= slot_idx) {
                const bool allow_storage = (resources_[r].format == TextureFormat::R32Uint ||
                                            resources_[r].format == TextureFormat::R32Float);
                const bool render_att = (resources_[r].format != TextureFormat::R32Uint) ||
                                        (resources_[r].name.find("Pick") != std::string::npos);
                transient_pool_.push_back(device.create_texture(TextureDesc{
                    resources_[r].name, resources_[r].width, resources_[r].height, 1, 1,
                    resources_[r].format, render_att, allow_storage, true, true}));
            }
            const RhiTextureHandle bound_tex = transient_pool_[slot_idx];
            scratch_aliased_slots_.push_back(PoolSlot{
                scratch_lifetimes_[r].last, resources_[r].width, resources_[r].height,
                resources_[r].format, bound_tex});
            resource_to_texture_[r] = bound_tex;
        }
    }
    res.transient_textures_allocated = static_cast<uint32_t>(scratch_aliased_slots_.size());
    return res;
}

void RenderGraph::execute(const RgCompileResult& compiled) noexcept {
    last_pass_timings_.clear();
    last_pass_timings_.reserve(compiled.execution_order.size());
    for (uint32_t idx : compiled.execution_order) {
        if (idx < passes_.size() && !passes_[idx].culled && passes_[idx].execute) {
            const auto t0 = std::chrono::steady_clock::now();
            passes_[idx].execute();
            const double ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            last_pass_timings_.push_back(RgPassTiming{passes_[idx].name, ms});
        }
    }
}

} // namespace moonlite::rhi
