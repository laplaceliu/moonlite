#include "moonlite/script/luau_vm.hpp"
#include "moonlite/core/log.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/script/buffer_protocol.hpp"
#include "moonlite/script/luau_trampoline.hpp"

#include <lua.h>
#include <lualib.h>

#ifdef MOONLITE_ENABLE_LUAU_COMPILER
#include <luacode.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace moonlite::script {

namespace {

constexpr int kTagEntity = static_cast<int>(UserdataTag::Entity);
constexpr int kTagMesh = static_cast<int>(UserdataTag::MeshHandle);
constexpr int kTagAudio = static_cast<int>(UserdataTag::AudioClip);

LuauVm* get_vm(lua_State* L) noexcept {
    return static_cast<LuauVm*>(lua_callbacks(L)->userdata);
}

void* luau_custom_alloc(void* ud, void* ptr, size_t osize, size_t nsize) noexcept {
    auto* vm = static_cast<LuauVm*>(ud);
    auto& stats = vm->mutable_alloc_stats();

    if (nsize == 0) {
        if (ptr) {
            std::free(ptr);
            stats.live_bytes = (stats.live_bytes >= osize) ? (stats.live_bytes - osize) : 0;
        }
        return nullptr;
    }

    const size_t projected = (stats.live_bytes >= osize ? stats.live_bytes - osize : 0) + nsize;
    if (stats.global_limit_bytes > 0 && projected > stats.global_limit_bytes) {
        return nullptr; // Triggers LUA_ERRMEM
    }

    void* next = std::realloc(ptr, nsize);
    if (!next) return nullptr;

    stats.live_bytes = projected;
    if (stats.live_bytes > stats.peak_bytes) {
        stats.peak_bytes = stats.live_bytes;
    }
    if (nsize > osize) {
        stats.frame_alloc_bytes += (nsize - osize);
    }
    ++stats.frame_alloc_count;
    return next;
}

void on_luau_interrupt(lua_State* L, int gc) noexcept {
    if (gc >= 0) {
        return; // Never longjmp out of GC steps
    }
    LuauVm* vm = get_vm(L);
    if (!vm) return;

    auto& wd = vm->mutable_watchdog();
    ++wd.interrupt_ticks;

    // 1. Sticky fuse: once tripped, every subsequent interrupt throws (defeats `while true do pcall(...) end`)
    if (wd.sticky_cpu_tripped) {
        luaL_error(L, "script cpu deadline exceeded");
    }
    if (wd.sticky_mem_tripped) {
        luaL_error(L, "script memcat memory limit exceeded");
    }

    // 2. Check per-category memory budget inside interrupt (ecs_luau_binding.md §3.1)
    const uint8_t cat = wd.active_memcat;
    const size_t cat_limit = wd.memcat_limits[cat];
    if (cat_limit > 0) {
        const size_t used = lua_totalbytes(L, cat);
        if (used > wd.memcat_peaks[cat]) {
            wd.memcat_peaks[cat] = used;
        }
        if (used > cat_limit) {
            wd.sticky_mem_tripped = true;
            luaL_error(L, "script memcat memory limit exceeded");
        }
    }

    // 3. Sample monotonic clock every N interrupts to amortize clock cost
    if (wd.deadline_active) {
        const uint32_t interval = wd.sample_interval == 0 ? 1u : wd.sample_interval;
        if ((wd.interrupt_ticks % interval) == 0 || interval == 1) {
            if (std::chrono::steady_clock::now() >= wd.deadline) {
                wd.sticky_cpu_tripped = true;
                luaL_error(L, "script cpu deadline exceeded");
            }
        }
    }
}

void resource_handle_dtor(lua_State* /*L*/, void* userdata) noexcept {
    auto* box = static_cast<ResourceHandleBox*>(userdata);
    if (box && !box->released && box->pool) {
        box->pool->release_script_ref(box->resource_id);
        box->released = true;
    }
}

// ---------------- Non-longjmping inner BindResult implementations ----------------

BindResult impl_spawn(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    if (!vm) return std::unexpected("vm missing");
    const EntityId id = vm->world().commands().defer_spawn(vm->world());
    if (id.is_null()) return std::unexpected("entity capacity exhausted");
    lua_pushlightuserdatatagged(L, reinterpret_cast<void*>(id.to_bits()), kTagEntity);
    return 1;
}

BindResult impl_destroy(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    vm->world().commands().defer_destroy(id);
    return 0;
}

BindResult impl_is_alive(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    lua_pushboolean(L, vm->world().is_alive(id) ? 1 : 0);
    return 1;
}

BindResult impl_entity_bits(lua_State* L) noexcept {
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    lua_pushunsigned(L, static_cast<unsigned>(id.to_bits()));
    return 1;
}

BindResult impl_add_transform(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    if (!vm->world().is_alive_or_reserved(id)) {
        return std::unexpected("invalid or dead entity");
    }

    Transform t{};
    if (const float* v = lua_tovector(L, 2)) {
        if (!is_finite(Vec3{v[0], v[1], v[2]})) return std::unexpected("non-finite position");
        t.position = {v[0], v[1], v[2]};
    }
    if (lua_gettop(L) >= 6) {
        int ok[4]{};
        const float qx = static_cast<float>(lua_tonumberx(L, 3, &ok[0]));
        const float qy = static_cast<float>(lua_tonumberx(L, 4, &ok[1]));
        const float qz = static_cast<float>(lua_tonumberx(L, 5, &ok[2]));
        const float qw = static_cast<float>(lua_tonumberx(L, 6, &ok[3]));
        if (ok[0] && ok[1] && ok[2] && ok[3]) {
            const Quat q{qx, qy, qz, qw};
            if (!is_finite(q)) return std::unexpected("non-finite quaternion");
            t.rotation = q.normalized();
        }
    }
    vm->world().commands().defer_add<Transform>(id, t);
    return 0;
}

BindResult impl_add_velocity(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    if (!vm->world().is_alive_or_reserved(id)) {
        return std::unexpected("invalid or dead entity");
    }
    Velocity vel{};
    if (const float* v = lua_tovector(L, 2)) {
        if (!is_finite(Vec3{v[0], v[1], v[2]})) return std::unexpected("non-finite velocity");
        vel.linear = {v[0], v[1], v[2]};
    }
    vm->world().commands().defer_add<Velocity>(id, vel);
    return 0;
}

BindResult impl_add_mesh_renderer(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    if (!vm->world().is_alive_or_reserved(id)) {
        return std::unexpected("invalid or dead entity");
    }
    int ok1 = 0, ok2 = 0;
    const lua_Integer mesh_id = lua_tointegerx(L, 2, &ok1);
    const lua_Integer mat_id = lua_tointegerx(L, 3, &ok2);
    if (!ok1 || !ok2 || mesh_id < 0 || mat_id < 0) {
        return std::unexpected("invalid mesh or material id");
    }
    vm->world().commands().defer_add<MeshRenderer>(
        id, MeshRenderer{static_cast<uint32_t>(mesh_id), static_cast<uint32_t>(mat_id), 1});
    return 0;
}

BindResult impl_get_position(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    const Transform* t = vm->world().try_get<Transform>(id);
    if (!t) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushvector(L, t->position.x, t->position.y, t->position.z);
    return 1;
}

BindResult impl_set_position(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const float* v = lua_tovector(L, 2);
    if (!v) return std::unexpected("arg #2 must be a vector");
    const Vec3 pos{v[0], v[1], v[2]};
    if (!is_finite(pos)) return std::unexpected("non-finite position");

    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    Transform* t = vm->world().try_get_mut<Transform>(id);
    if (!t) return std::unexpected("entity missing Transform");
    t->position = pos;
    t->dirty = 1;
    return 0;
}

// High-frequency zero-copy buffer commit (ecs_luau_binding.md §2.2)
BindResult impl_commit_transforms(lua_State* L) noexcept {
    size_t len = 0;
    const void* raw = lua_tobuffer(L, 1, &len);
    if (!raw) return std::unexpected("arg #1 must be a buffer");

    int isnum = 0;
    const lua_Integer count = lua_tointegerx(L, 2, &isnum);
    constexpr size_t kHeader = sizeof(BufferFrameHeader);
    if (!isnum || count < 0 || len < kHeader ||
        static_cast<size_t>(count) > (len - kHeader) / sizeof(TransformPacket)) {
        return std::unexpected("buffer out of bounds");
    }

    const BufferFrameHeader hdr = read_buffer_header(raw);
    if (hdr.magic_ver != BufferFrameHeader::kMagicVer ||
        hdr.layout_id != BufferFrameHeader::kLayoutTransform48) {
        return std::unexpected("invalid buffer frame header");
    }

    LuauVm* vm = get_vm(L);
    EcsWorld& world = vm->world();
    const auto* base = static_cast<const std::byte*>(raw) + kHeader;

    for (lua_Integer i = 0; i < count; ++i) {
        TransformPacket p;
        std::memcpy(&p, base + static_cast<size_t>(i) * sizeof(TransformPacket), sizeof(TransformPacket));
        if (!all_finite(p)) continue; // Sanitize script floats
        if (Transform* t = world.try_get_mut<Transform>(EntityId::from_bits(p.entity_bits))) {
            t->set(p.pos, p.rot);
        }
    }
    return 0;
}

// Reverse Engine -> Script write into preallocated Luau buffer with truncated flag (ecs_luau_binding.md §2.2)
BindResult impl_read_transforms(lua_State* L) noexcept {
    size_t len = 0;
    void* raw = lua_tobuffer(L, 1, &len);
    if (!raw) return std::unexpected("arg #1 must be a buffer");

    int isnum = 0;
    const lua_Integer max_req = lua_tointegerx(L, 2, &isnum);
    constexpr size_t kHeader = sizeof(BufferFrameHeader);
    if (!isnum || max_req < 0 || len < kHeader) {
        return std::unexpected("buffer out of bounds");
    }

    const size_t buf_cap = (len - kHeader) / sizeof(TransformPacket);
    const size_t cap = std::min(buf_cap, static_cast<size_t>(max_req));

    LuauVm* vm = get_vm(L);
    auto* base = static_cast<std::byte*>(raw) + kHeader;
    size_t written = 0;
    bool truncated = false;

    vm->world().each<Transform>([&](EntityId id, Transform& t) {
        if (written >= cap) {
            truncated = true;
            return;
        }
        TransformPacket p;
        p.entity_bits = static_cast<uint32_t>(id.to_bits());
        p.flags = t.dirty;
        p.pos[0] = t.position.x;
        p.pos[1] = t.position.y;
        p.pos[2] = t.position.z;
        p.rot[0] = t.rotation.x;
        p.rot[1] = t.rotation.y;
        p.rot[2] = t.rotation.z;
        p.rot[3] = t.rotation.w;
        p.pad0 = 0.0f;
        std::memcpy(base + written * sizeof(TransformPacket), &p, sizeof(TransformPacket));
        ++written;
    });

    BufferFrameHeader hdr;
    hdr.magic_ver = BufferFrameHeader::kMagicVer;
    hdr.count = static_cast<uint32_t>(written);
    hdr.layout_id = BufferFrameHeader::kLayoutTransform48;
    hdr.flags = truncated ? BufferFrameHeader::kFlagTruncated : 0u;
    write_buffer_header(raw, hdr);

    lua_pushinteger(L, static_cast<lua_Integer>(written));
    return 1;
}

BindResult impl_alive_count(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    lua_pushinteger(L, static_cast<lua_Integer>(vm->world().alive_count()));
    return 1;
}

BindResult impl_has_capability(lua_State* L) noexcept {
    size_t slen = 0;
    const char* s = lua_tolstring(L, 1, &slen);
    if (!s) return std::unexpected("arg #1 must be capability string");
    LuauVm* vm = get_vm(L);
    lua_pushboolean(L, vm->has_capability(std::string_view(s, slen)) ? 1 : 0);
    return 1;
}

BindResult impl_resource_destroy(lua_State* L) noexcept {
    void* ud = lua_touserdata(L, 1);
    if (!ud) return std::unexpected("invalid resource handle");
    const int tag = lua_userdatatag(L, 1);
    if (tag != kTagMesh && tag != kTagAudio) {
        return std::unexpected("unexpected userdata tag");
    }
    auto* box = static_cast<ResourceHandleBox*>(ud);
    if (!box->released && box->pool) {
        box->pool->explicit_destroy(box->resource_id);
        box->pool->release_script_ref(box->resource_id);
        box->released = true;
    }
    return 0;
}

BindResult impl_resource_is_alive(lua_State* L) noexcept {
    void* ud = lua_touserdata(L, 1);
    if (!ud) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const int tag = lua_userdatatag(L, 1);
    if (tag != kTagMesh && tag != kTagAudio) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const auto* box = static_cast<const ResourceHandleBox*>(ud);
    const bool alive = (!box->released && box->pool && box->pool->is_alive(box->resource_id));
    lua_pushboolean(L, alive ? 1 : 0);
    return 1;
}

// VFS-only `require` implementation (ecs_luau_binding.md §3.3)
BindResult impl_vfs_require(lua_State* L) noexcept {
    size_t len = 0;
    const char* raw_name = lua_tolstring(L, 1, &len);
    if (!raw_name || len == 0) {
        return std::unexpected("require expects module name string");
    }

    LuauVm* vm = get_vm(L);
    const std::string mod_name(raw_name, len);

    // Check _MODULES cache in registry
    lua_getfield(L, LUA_REGISTRYINDEX, "_MOONLITE_MODULES");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, mod_name.c_str());
        if (!lua_isnil(L, -1)) {
            return 1; // Cached module export
        }
        lua_pop(L, 1);
    }

    bool is_bytecode = false;
    auto mod_res = vm->vfs().resolve_module(mod_name, &is_bytecode);
    if (!mod_res) {
        return std::unexpected("module not found in VFS");
    }

    std::vector<std::byte> bytecode;
    if (is_bytecode) {
        bytecode = std::move(*mod_res);
    } else {
        auto comp = LuauVm::compile_source(
            std::string_view(reinterpret_cast<const char*>(mod_res->data()), mod_res->size()), 1);
        if (!comp) {
            return std::unexpected("failed to compile module");
        }
        bytecode = std::move(*comp);
    }

    lua_State* mod_thread = lua_newthread(L);
    luaL_sandboxthread(mod_thread);

    const std::string chunk_name = "@" + mod_name;
    const int load_rc = luau_load(
        mod_thread,
        chunk_name.c_str(),
        reinterpret_cast<const char*>(bytecode.data()),
        bytecode.size(),
        0);
    if (load_rc != 0) {
        lua_pop(L, 1); // pop mod_thread
        return std::unexpected("module bytecode load failed");
    }

    const int call_rc = lua_resume(mod_thread, L, 0);
    if (call_rc != LUA_OK) {
        lua_pop(L, 1); // pop mod_thread
        return std::unexpected("module runtime error during require");
    }

    if (lua_gettop(mod_thread) == 0) {
        lua_pushboolean(mod_thread, 1);
    }
    lua_xmove(mod_thread, L, 1); // move return value to L
    lua_remove(L, -2);           // remove mod_thread

    // Store in _MOONLITE_MODULES[mod_name]
    lua_getfield(L, LUA_REGISTRYINDEX, "_MOONLITE_MODULES");
    if (lua_istable(L, -1)) {
        lua_pushvalue(L, -2);
        lua_setfield(L, -2, mod_name.c_str());
    }
    lua_pop(L, 1); // pop _MOONLITE_MODULES

    return 1;
}

// Sanitized debug.traceback wrapper
int lua_sanitized_traceback(lua_State* L) noexcept {
    const char* msg = lua_tostring(L, 1);
    luaL_traceback(L, L, msg ? msg : "", 1);
    return 1;
}

void setup_resource_metatable(lua_State* L, int tag) noexcept {
    lua_createtable(L, 0, 2);
    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, luau_trampoline<impl_resource_destroy>, "destroy");
    lua_setfield(L, -2, "destroy");
    lua_pushcfunction(L, luau_trampoline<impl_resource_is_alive>, "is_alive");
    lua_setfield(L, -2, "is_alive");
    lua_setfield(L, -2, "__index");
    lua_setuserdatametatable(L, tag);
    lua_setuserdatadtor(L, tag, &resource_handle_dtor);
}

} // namespace

// ---------------- LuauVm ----------------

LuauVm::LuauVm(EcsWorld& world, Vfs& vfs, LuauSandboxConfig config) noexcept
    : world_(world), vfs_(vfs), config_(config) {
    alloc_stats_.global_limit_bytes = config_.global_memory_limit_bytes;
}

LuauVm::~LuauVm() noexcept {
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
}

VoidResult LuauVm::initialize() noexcept {
    if (L_) return {};

    L_ = lua_newstate(&luau_custom_alloc, this);
    if (!L_) {
        return make_error(ErrorCode::OutOfMemory, "failed to create Luau state");
    }

    lua_Callbacks* cb = lua_callbacks(L_);
    cb->userdata = this;
    cb->interrupt = &on_luau_interrupt;

    luaL_openlibs(L_);

    // Tag names & resource metatables
    lua_setlightuserdataname(L_, kTagEntity, "Entity");
    setup_resource_metatable(L_, kTagMesh);
    setup_resource_metatable(L_, kTagAudio);

    // Module cache & persistent hot-reload table in registry
    lua_newtable(L_);
    lua_setfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_MODULES");
    lua_newtable(L_);
    lua_setfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_PERSISTENT");

    // Sanitize globals (ecs_luau_binding.md §3.3)
    if (!config_.allow_loadstring) {
        lua_pushnil(L_);
        lua_setglobal(L_, "loadstring");
    }

    // Replace debug with sanitized table exposing only traceback
    lua_createtable(L_, 0, 1);
    lua_pushcfunction(L_, lua_sanitized_traceback, "traceback");
    lua_setfield(L_, -2, "traceback");
    lua_setglobal(L_, "debug");

    // VFS-scoped require
    lua_pushcfunction(L_, luau_trampoline<impl_vfs_require>, "require");
    lua_setglobal(L_, "require");

    // Persistent hot-reload state table
    lua_getfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_PERSISTENT");
    lua_setglobal(L_, "persistent");

    // Register `moonlite` API table
    static const luaL_Reg kMoonliteFuncs[] = {
        {"spawn", luau_trampoline<impl_spawn>},
        {"destroy", luau_trampoline<impl_destroy>},
        {"is_alive", luau_trampoline<impl_is_alive>},
        {"entity_bits", luau_trampoline<impl_entity_bits>},
        {"add_transform", luau_trampoline<impl_add_transform>},
        {"add_velocity", luau_trampoline<impl_add_velocity>},
        {"add_mesh_renderer", luau_trampoline<impl_add_mesh_renderer>},
        {"get_position", luau_trampoline<impl_get_position>},
        {"set_position", luau_trampoline<impl_set_position>},
        {"commit_transforms", luau_trampoline<impl_commit_transforms>},
        {"read_transforms", luau_trampoline<impl_read_transforms>},
        {"alive_count", luau_trampoline<impl_alive_count>},
        {"has_capability", luau_trampoline<impl_has_capability>},
        {nullptr, nullptr},
    };
    luaL_register(L_, "moonlite", kMoonliteFuncs);
    lua_pop(L_, 1);

    // Freeze globals and enable safeenv
    luaL_sandbox(L_);

    // Keep `persistent` writable across hot reloads while globals/libs remain frozen
    lua_getfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_PERSISTENT");
    if (lua_istable(L_, -1)) {
        lua_setreadonly(L_, -1, 0);
    }
    lua_pop(L_, 1);

    return {};
}

Result<std::vector<std::byte>> LuauVm::compile_source(std::string_view source, int opt_level) noexcept {
#ifdef MOONLITE_ENABLE_LUAU_COMPILER
    lua_CompileOptions opts{};
    opts.optimizationLevel = opt_level;
    opts.debugLevel = 1;
    opts.typeInfoLevel = 1;
    size_t out_sz = 0;
    char* bc = luau_compile(source.data(), source.size(), &opts, &out_sz);
    if (!bc) {
        return make_error(ErrorCode::ScriptCompileError, "luau_compile returned null");
    }
    std::vector<std::byte> res(out_sz);
    std::memcpy(res.data(), bc, out_sz);
    std::free(bc);

    // Luau signals compile errors by encoding leading byte 0 in bytecode
    if (!res.empty() && static_cast<uint8_t>(res[0]) == 0) {
        log_message(LogLevel::Error, "Luau",
                    std::string_view(reinterpret_cast<const char*>(res.data() + 1), res.size() - 1));
        return make_error(ErrorCode::ScriptCompileError, "luau syntax/compile error");
    }
    return res;
#else
    (void)source;
    (void)opt_level;
    return make_error(ErrorCode::UnsupportedVersion, "Luau compiler disabled in runtime build");
#endif
}

void LuauVm::begin_budget(uint8_t memcat, double deadline_ms) noexcept {
    const double eff_ms = (deadline_ms > 0.0) ? deadline_ms : config_.default_cpu_deadline_ms;
    watchdog_.active_memcat = memcat;
    watchdog_.sticky_cpu_tripped = false;
    watchdog_.sticky_mem_tripped = false;
    watchdog_.sample_interval = config_.interrupt_sample_interval;
    if (eff_ms > 0.0) {
        watchdog_.deadline_active = true;
        watchdog_.deadline = std::chrono::steady_clock::now() +
                             std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                 std::chrono::duration<double, std::milli>(eff_ms));
    } else {
        watchdog_.deadline_active = false;
    }
}

void LuauVm::end_budget() noexcept {
    watchdog_.deadline_active = false;
}

VoidResult LuauVm::run_protected_thread(lua_State* thread, int nargs, uint8_t memcat, double deadline_ms) noexcept {
    lua_setmemcat(thread, memcat);
    const auto token = world_.commands().begin_segment();
    begin_budget(memcat, deadline_ms);

    const int rc = lua_resume(thread, L_, nargs);

    end_budget();

    if (rc == LUA_OK) {
        world_.commands().commit_segment(token);
        return {};
    }

    // Script failed or tripped watchdog: roll back structural commands & reserved slots
    world_.commands().rollback_segment(token, world_);

    if (const char* msg = lua_tostring(thread, -1)) {
        log_message(LogLevel::Error, "Luau", msg);
    }

    if (watchdog_.sticky_cpu_tripped) {
        return make_error(ErrorCode::ScriptTimeout, "script cpu deadline exceeded");
    }
    if (watchdog_.sticky_mem_tripped || rc == LUA_ERRMEM) {
        return make_error(ErrorCode::ScriptMemoryLimit, "script memory limit exceeded");
    }
    return make_error(ErrorCode::ScriptRuntimeError, "script runtime error");
}

VoidResult LuauVm::exec_bytecode(std::span<const std::byte> bytecode,
                                 std::string_view chunk_name,
                                 uint8_t memcat,
                                 double deadline_ms) noexcept {
    if (!L_) return make_error(ErrorCode::InternalError, "LuauVm not initialized");

    lua_State* thread = lua_newthread(L_);
    lua_setmemcat(thread, memcat);
    luaL_sandboxthread(thread);

    const std::string cname(chunk_name);
    const int load_rc = luau_load(
        thread,
        cname.c_str(),
        reinterpret_cast<const char*>(bytecode.data()),
        bytecode.size(),
        0);
    if (load_rc != 0) {
        if (const char* err = lua_tostring(thread, -1)) {
            log_message(LogLevel::Error, "Luau", err);
        }
        lua_pop(L_, 1);
        return make_error(ErrorCode::ScriptCompileError, "failed to load bytecode");
    }

    auto res = run_protected_thread(thread, 0, memcat, deadline_ms);
    lua_pop(L_, 1); // pop thread from L_
    return res;
}

VoidResult LuauVm::exec_source(std::string_view source,
                               std::string_view chunk_name,
                               uint8_t memcat,
                               double deadline_ms) noexcept {
    auto bc = compile_source(source, 1);
    if (!bc) return std::unexpected(bc.error());
    return exec_bytecode(*bc, chunk_name, memcat, deadline_ms);
}

VoidResult LuauVm::call_module_function(std::string_view module_name,
                                        std::string_view fn_name,
                                        double arg_dt,
                                        uint8_t memcat,
                                        double deadline_ms) noexcept {
    if (!L_) return make_error(ErrorCode::InternalError, "LuauVm not initialized");

    lua_State* thread = lua_newthread(L_);
    lua_setmemcat(thread, memcat);
    luaL_sandboxthread(thread);

    // Ensure module is loaded via VFS require
    lua_getglobal(thread, "require");
    lua_pushlstring(thread, module_name.data(), module_name.size());
    begin_budget(memcat, deadline_ms);
    const int req_rc = lua_pcall(thread, 1, 1, 0);
    end_budget();
    if (req_rc != LUA_OK) {
        if (const char* err = lua_tostring(thread, -1)) {
            log_message(LogLevel::Error, "Luau", err);
        }
        lua_pop(L_, 1);
        return make_error(ErrorCode::ScriptRuntimeError, "failed to require module");
    }

    if (!lua_istable(thread, -1)) {
        lua_pop(L_, 1);
        return make_error(ErrorCode::ScriptRuntimeError, "module did not return table");
    }

    const std::string fn(fn_name);
    lua_getfield(thread, -1, fn.c_str());
    if (!lua_isfunction(thread, -1)) {
        lua_pop(L_, 1);
        return make_error(ErrorCode::NotFound, "module function not found");
    }

    lua_pushnumber(thread, arg_dt);
    auto res = run_protected_thread(thread, 1, memcat, deadline_ms);
    lua_pop(L_, 1);
    return res;
}

VoidResult LuauVm::hot_reload_module(std::string_view module_name, uint8_t memcat) noexcept {
    if (!L_) return make_error(ErrorCode::InternalError, "LuauVm not initialized");
    const std::string mod(module_name);

    // Clear module from _MOONLITE_MODULES so next require loads fresh bytecode/source
    // while `persistent` global table remains intact.
    lua_getfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_MODULES");
    if (lua_istable(L_, -1)) {
        lua_pushnil(L_);
        lua_setfield(L_, -2, mod.c_str());
    }
    lua_pop(L_, 1);

    // Trigger immediate require to verify & prime new module
    lua_State* thread = lua_newthread(L_);
    lua_setmemcat(thread, memcat);
    luaL_sandboxthread(thread);
    lua_getglobal(thread, "require");
    lua_pushlstring(thread, mod.data(), mod.size());
    auto res = run_protected_thread(thread, 1, memcat, config_.default_cpu_deadline_ms);
    lua_pop(L_, 1);
    return res;
}

void LuauVm::set_memcat_limit(uint8_t cat, size_t max_bytes) noexcept {
    watchdog_.memcat_limits[cat] = max_bytes;
}

size_t LuauVm::memcat_bytes(uint8_t cat) const noexcept {
    if (!L_) return 0;
    return lua_totalbytes(L_, cat);
}

void LuauVm::reset_frame_alloc_stats() noexcept {
    alloc_stats_.frame_alloc_bytes = 0;
    alloc_stats_.frame_alloc_count = 0;
}

void LuauVm::grant_capability(std::string_view name, bool enabled) noexcept {
    capabilities_[std::string(name)] = enabled;
}

bool LuauVm::has_capability(std::string_view name) const noexcept {
    auto it = capabilities_.find(std::string(name));
    return it != capabilities_.end() && it->second;
}

int LuauVm::push_resource_handle(lua_State* thread, ResourceHandleTarget* pool, uint32_t resource_id, UserdataTag tag) noexcept {
    const int itag = static_cast<int>(tag);
    void* mem = lua_newuserdatataggedwithmetatable(thread, sizeof(ResourceHandleBox), itag);
    auto* box = static_cast<ResourceHandleBox*>(mem);
    box->pool = pool;
    box->resource_id = resource_id;
    box->tag = tag;
    box->released = false;
    if (pool) {
        pool->add_script_ref(resource_id);
    }
    return 1;
}

std::string LuauVm::generate_d_luau() noexcept {
    return R"(--!strict
-- Auto-generated MoonLite Engine Luau Type Definitions (.d.luau)

export type Entity = any
export type ResourceHandle = {
    destroy: (self: ResourceHandle) -> (),
    is_alive: (self: ResourceHandle) -> boolean,
}

declare moonlite: {
    spawn: () -> Entity,
    destroy: (entity: Entity) -> (),
    is_alive: (entity: Entity) -> boolean,
    entity_bits: (entity: Entity) -> number,
    add_transform: (entity: Entity, pos: vector, qx: number?, qy: number?, qz: number?, qw: number?) -> (),
    add_velocity: (entity: Entity, vel: vector) -> (),
    add_mesh_renderer: (entity: Entity, meshId: number, materialId: number) -> (),
    get_position: (entity: Entity) -> vector?,
    set_position: (entity: Entity, pos: vector) -> (),
    commit_transforms: (buf: buffer, count: number) -> (),
    read_transforms: (buf: buffer, maxCount: number) -> number,
    alive_count: () -> number,
    has_capability: (name: string) -> boolean,
}

declare persistent: { [string]: any }
)";
}

} // namespace moonlite::script
