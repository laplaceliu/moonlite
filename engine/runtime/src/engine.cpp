#include "moonlite/runtime/engine.hpp"
#include "moonlite/core/log.hpp"

namespace moonlite {

MoonLiteEngine::MoonLiteEngine(platform::PlatformHost& host, EngineConfig cfg) noexcept
    : host_(host),
      config_(cfg),
      jobs_(0, cfg.single_threaded),
      loop_(cfg.loop_config),
      world_(&memory_.slab()),
      rhi_(cfg.adapter_caps),
      physics_(&jobs_),
      luau_(std::make_unique<script::LuauVm>(world_, vfs_, cfg.script_config)) {}

MoonLiteEngine::~MoonLiteEngine() noexcept {
    // Explicitly close Luau VM before ECS/RHI/Audio/Memory subsystems are destroyed (ecs_luau_binding.md §1.2)
    luau_.reset();
}

VoidResult MoonLiteEngine::initialize() noexcept {
    rhi_.set_on_graphics_reset([this](uint32_t gen) {
        host_.on_graphics_reset(gen);
    });

    if (config_.enable_webgpu) {
        const auto surf = host_.native_surface();
        if (auto r = rhi_.initialize_webgpu(surf); !r) {
            log_message(LogLevel::Warn, "WebGPU", r.error().message);
        } else if (config_.render_to_surface && surf.kind != platform::NativeSurfaceDesc::Kind::None) {
            const auto vp = host_.viewport();
            (void)rhi_.configure_surface(vp.width, vp.height);
        }
    }

    if (auto r = renderer_.initialize(rhi_, config_.render_to_surface); !r) {
        return r;
    }

    luau_->set_mesh_pool(&rhi_);
    luau_->set_audio_pool(&audio_);
    if (auto r = luau_->initialize(); !r) {
        return r;
    }

    log_message(LogLevel::Info, "MoonLite", "Engine initialized");
    return {};
}

VoidResult MoonLiteEngine::boot_gpak(GpakPackage pkg) noexcept {
    const auto& manifest = pkg.manifest();
    if (!pkg.is_engine_compatible(EngineVersion::kMajor, EngineVersion::kMinor,
                                  EngineVersion::kMinBytecodeVersion, EngineVersion::kMaxBytecodeVersion)) {
        return make_error(ErrorCode::UnsupportedVersion, "gpak engine or bytecode version incompatible");
    }

    // Grant capabilities declared in manifest
    const uint64_t caps = manifest.capabilities_mask;
    luau_->grant_capability("cloud_save", (caps & static_cast<uint64_t>(CapabilityFlag::CloudSave)) != 0);
    luau_->grant_capability("leaderboard", (caps & static_cast<uint64_t>(CapabilityFlag::Leaderboard)) != 0);
    luau_->grant_capability("iap", (caps & static_cast<uint64_t>(CapabilityFlag::IAP)) != 0);
    luau_->grant_capability("multiplayer", (caps & static_cast<uint64_t>(CapabilityFlag::Multiplayer)) != 0);

    entry_module_ = manifest.entry_module;
    if (auto r = vfs_.mount_gpak(std::move(pkg)); !r) {
        return r;
    }

    if (!entry_module_.empty()) {
        has_entry_module_ = true;
        auto init_res = luau_->call_module_function(entry_module_, "on_init", 0.0);
        world_.flush_commands();
        if (!init_res && init_res.error().code != ErrorCode::NotFound) {
            return init_res;
        }
    }
    return {};
}

FrameTiming MoonLiteEngine::tick(double dt_seconds) noexcept {
    memory_.frame().reset();
    luau_->reset_frame_alloc_stats();
    task_graph_.tick();

    const auto vp = host_.viewport();
    const uint32_t width = vp.width > 0 ? vp.width : 1280;
    const uint32_t height = vp.height > 0 ? vp.height : 720;

    return loop_.step(
        dt_seconds,
        [&](double fixed_dt) {
            if (has_entry_module_) {
                (void)luau_->call_module_function(entry_module_, "on_update", fixed_dt);
                world_.flush_commands();
            }
            physics_.step(static_cast<float>(fixed_dt), &jobs_);
            physics_.sync_to_ecs(world_);
        },
        [&](double /*alpha*/) {
            transforms_.update(world_);
            renderer_.build_and_render(rhi_, render_graph_, world_, transforms_, camera_, {}, width, height);
            if (config_.render_to_surface) {
                (void)rhi_.present_surface();
            }
            float stereo_mix[512];
            audio_.mix_and_submit(stereo_mix);
        });
}

VoidResult MoonLiteEngine::hot_reload_script(std::string_view module_name, std::vector<std::byte> new_data) noexcept {
    std::string vpath = "scripts/" + std::string(module_name);
    if (new_data.size() > 0 && static_cast<uint8_t>(new_data[0]) < 16) {
        vpath += ".luauc";
    } else {
        vpath += ".luau";
    }
    vfs_.put_overlay_file(std::move(vpath), std::move(new_data));
    auto res = luau_->hot_reload_module(module_name);
    world_.flush_commands();
    return res;
}

VoidResult MoonLiteEngine::simulate_device_lost() noexcept {
    return rhi_.handle_device_lost();
}

} // namespace moonlite
