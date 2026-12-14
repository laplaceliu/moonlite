#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/script/resource_handle.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct lua_State;

namespace moonlite::script {

struct LuauSandboxConfig {
    size_t global_memory_limit_bytes{256ULL * 1024ULL * 1024ULL}; // 256 MB hard limit
    double default_cpu_deadline_ms{4.0};
    uint32_t interrupt_sample_interval{1024};
    bool allow_loadstring{false};
    bool strict_vfs_require{true};
};

struct LuauAllocStats {
    size_t live_bytes{0};
    size_t peak_bytes{0};
    size_t frame_alloc_bytes{0};
    size_t frame_alloc_count{0};
    size_t global_limit_bytes{0};
};

struct LuauWatchdogState {
    uint64_t interrupt_ticks{0};
    uint32_t sample_interval{1024};
    std::chrono::steady_clock::time_point deadline{};
    bool deadline_active{false};
    bool sticky_cpu_tripped{false};
    bool sticky_mem_tripped{false};
    uint8_t active_memcat{0};
    std::array<size_t, 256> memcat_limits{}; // 0 = unlimited (bounded by global cap)
    std::array<size_t, 256> memcat_peaks{};
};

// Luau VM Host Context with:
// - Custom lua_Alloc (global cap + per-frame GC allocation telemetry)
// - Sticky interrupt watchdog (prevents `while true do pcall(busy) end` bypass)
// - Per-memcat quota enforcement inside interrupt
// - Sandboxed global env + VFS-only require + hot reload
// - Segmented deferred ECS command execution
class LuauVm {
public:
    explicit LuauVm(EcsWorld& world, Vfs& vfs, LuauSandboxConfig config = {}) noexcept;
    ~LuauVm() noexcept;

    LuauVm(const LuauVm&) = delete;
    LuauVm& operator=(const LuauVm&) = delete;

    VoidResult initialize() noexcept;

    // Compile Luau source to bytecode (available when MOONLITE_ENABLE_LUAU_COMPILER=1)
    static Result<std::vector<std::byte>> compile_source(std::string_view source, int opt_level = 1) noexcept;

    // Run bytecode or source in a sandboxed thread with memcat & CPU deadline
    VoidResult exec_bytecode(std::span<const std::byte> bytecode,
                             std::string_view chunk_name,
                             uint8_t memcat = 0,
                             double deadline_ms = -1.0) noexcept;

    VoidResult exec_source(std::string_view source,
                           std::string_view chunk_name,
                           uint8_t memcat = 0,
                           double deadline_ms = -1.0) noexcept;

    // Call global or loaded module function with command-queue segment atomicity & deadline
    VoidResult call_module_function(std::string_view module_name,
                                    std::string_view fn_name,
                                    double arg_dt = 0.0,
                                    uint8_t memcat = 0,
                                    double deadline_ms = -1.0) noexcept;

    // Hot reload module from VFS (invalidates require cache, preserves @persistent table)
    VoidResult hot_reload_module(std::string_view module_name, uint8_t memcat = 0) noexcept;

    // Memcat quota configuration (must be < global_memory_limit_bytes for Mod isolation)
    void set_memcat_limit(uint8_t cat, size_t max_bytes) noexcept;
    size_t memcat_bytes(uint8_t cat) const noexcept;

    // Frame telemetry
    void reset_frame_alloc_stats() noexcept;
    const LuauAllocStats& alloc_stats() const noexcept { return alloc_stats_; }
    const LuauWatchdogState& watchdog_state() const noexcept { return watchdog_; }

    // Capability object injection (ecs_luau_binding.md §3.3)
    void grant_capability(std::string_view name, bool enabled) noexcept;
    bool has_capability(std::string_view name) const noexcept;

    // Push resource handle userdata onto Lua stack (for tests/subsystems)
    int push_resource_handle(lua_State* thread, ResourceHandleTarget* pool, uint32_t resource_id, UserdataTag tag) noexcept;

    // Register custom resource pool for handle API
    void set_mesh_pool(ResourceHandleTarget* pool) noexcept { mesh_pool_ = pool; }
    void set_audio_pool(ResourceHandleTarget* pool) noexcept { audio_pool_ = pool; }

    EcsWorld& world() noexcept { return world_; }
    Vfs& vfs() noexcept { return vfs_; }
    lua_State* raw_state() noexcept { return L_; }

    // Generate --!strict .d.luau declaration file for luau-lsp
    static std::string generate_d_luau() noexcept;

    // Public for static interrupt/alloc callbacks
    LuauAllocStats& mutable_alloc_stats() noexcept { return alloc_stats_; }
    LuauWatchdogState& mutable_watchdog() noexcept { return watchdog_; }
    ResourceHandleTarget* mesh_pool() const noexcept { return mesh_pool_; }
    ResourceHandleTarget* audio_pool() const noexcept { return audio_pool_; }

private:
    void begin_budget(uint8_t memcat, double deadline_ms) noexcept;
    void end_budget() noexcept;
    VoidResult run_protected_thread(lua_State* thread, int nargs, uint8_t memcat, double deadline_ms) noexcept;

    EcsWorld& world_;
    Vfs& vfs_;
    LuauSandboxConfig config_;
    lua_State* L_{nullptr};
    LuauAllocStats alloc_stats_{};
    LuauWatchdogState watchdog_{};
    std::unordered_map<std::string, bool> capabilities_;
    ResourceHandleTarget* mesh_pool_{nullptr};
    ResourceHandleTarget* audio_pool_{nullptr};
};

} // namespace moonlite::script
