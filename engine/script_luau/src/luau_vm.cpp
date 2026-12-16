#include "moonlite/script/luau_vm.hpp"
#include "moonlite/core/log.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/script/buffer_protocol.hpp"
#include "moonlite/script/luau_trampoline.hpp"
#include "scheduler_prelude.hpp"

#include <lua.h>
#include <lualib.h>

#if MOONLITE_ENABLE_LUAU_COMPILER
#include <luacode.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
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

std::string normalize_chunk_source(const char* source) noexcept {
    if (!source) return {};
    std::string_view sv(source);
    if (!sv.empty() && (sv.front() == '@' || sv.front() == '=')) sv.remove_prefix(1);
    // Module chunks are loaded as "@scripts/foo" or "@foo"; breakpoint sources are normalized
    // to the module name / file stem used by DAP setBreakpoints.
    if (sv.rfind("scripts/", 0) == 0) sv.remove_prefix(8);
    return std::string(sv);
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

BindResult impl_raycast_batch(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    IScriptEngineBridge* bridge = vm->engine_bridge();
    size_t req_len = 0;
    size_t hit_len = 0;
    const void* req_raw = lua_tobuffer(L, 1, &req_len);
    void* hit_raw = lua_tobuffer(L, 2, &hit_len);
    if (!req_raw || !hit_raw) {
        return std::unexpected("raycast_batch expects (req_buffer, hit_buffer, count?)");
    }
    if (req_len < sizeof(BufferFrameHeader) || hit_len < sizeof(BufferFrameHeader)) {
        return std::unexpected("raycast buffers too small for frame header");
    }
    const BufferFrameHeader hdr = read_buffer_header(req_raw);
    if (hdr.magic_ver != BufferFrameHeader::kMagicVer ||
        hdr.layout_id != BufferFrameHeader::kLayoutRaycastReq32) {
        return std::unexpected("invalid raycast request buffer header");
    }
    uint32_t count = hdr.count;
    if (!lua_isnoneornil(L, 3)) {
        const lua_Integer req_count = lua_tointeger(L, 3);
        if (req_count < 0) return std::unexpected("negative raycast count");
        count = std::min(count, static_cast<uint32_t>(req_count));
    }
    const size_t max_reqs = (req_len - sizeof(BufferFrameHeader)) / sizeof(RaycastReqPacket);
    const size_t max_hits = (hit_len - sizeof(BufferFrameHeader)) / sizeof(RaycastHitPacket);
    const uint32_t safe_count = static_cast<uint32_t>(std::min<size_t>({count, max_reqs, max_hits}));

    const auto* req_bytes = static_cast<const std::byte*>(req_raw) + sizeof(BufferFrameHeader);
    auto* hit_bytes = static_cast<std::byte*>(hit_raw) + sizeof(BufferFrameHeader);

    constexpr size_t kStackMax = 64;
    RaycastReqPacket stack_reqs[kStackMax];
    RaycastHitPacket stack_hits[kStackMax];
    std::vector<RaycastReqPacket> heap_reqs;
    std::vector<RaycastHitPacket> heap_hits;

    std::span<RaycastReqPacket> req_span;
    std::span<RaycastHitPacket> hit_span;
    if (safe_count <= kStackMax) {
        req_span = std::span<RaycastReqPacket>(stack_reqs, safe_count);
        hit_span = std::span<RaycastHitPacket>(stack_hits, safe_count);
    } else {
        heap_reqs.resize(safe_count);
        heap_hits.resize(safe_count);
        req_span = heap_reqs;
        hit_span = heap_hits;
    }

    for (uint32_t i = 0; i < safe_count; ++i) {
        std::memcpy(&req_span[i], req_bytes + i * sizeof(RaycastReqPacket), sizeof(RaycastReqPacket));
        if (!all_finite(req_span[i])) {
            return std::unexpected("non-finite raycast request");
        }
    }

    uint32_t total_hits = 0;
    if (bridge && safe_count > 0) {
        total_hits = bridge->bridge_raycast_batch(req_span, hit_span);
    }
    for (uint32_t i = 0; i < safe_count; ++i) {
        std::memcpy(hit_bytes + i * sizeof(RaycastHitPacket), &hit_span[i], sizeof(RaycastHitPacket));
    }

    BufferFrameHeader out_hdr;
    out_hdr.magic_ver = BufferFrameHeader::kMagicVer;
    out_hdr.count = safe_count;
    out_hdr.layout_id = BufferFrameHeader::kLayoutRaycastHit32;
    out_hdr.flags = (safe_count < count) ? BufferFrameHeader::kFlagTruncated : 0u;
    write_buffer_header(hit_raw, out_hdr);

    lua_pushinteger(L, static_cast<lua_Integer>(total_hits));
    return 1;
}

BindResult impl_overlap_sphere(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3) || !lua_isnumber(L, 4)) {
        return std::unexpected("overlap_sphere expects (x, y, z, radius)");
    }
    const float x = static_cast<float>(lua_tonumber(L, 1));
    const float y = static_cast<float>(lua_tonumber(L, 2));
    const float z = static_cast<float>(lua_tonumber(L, 3));
    const float r = static_cast<float>(lua_tonumber(L, 4));
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(r) || r < 0.0f) {
        return std::unexpected("invalid overlap sphere parameters");
    }
    LuauVm* vm = get_vm(L);
    uint32_t ids[64]{};
    uint32_t found = 0;
    if (auto* bridge = vm->engine_bridge()) {
        found = bridge->bridge_overlap_sphere(x, y, z, r, ids);
    }
    lua_createtable(L, static_cast<int>(found), 0);
    for (uint32_t i = 0; i < found; ++i) {
        lua_pushinteger(L, static_cast<lua_Integer>(ids[i]));
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

BindResult impl_create_mesh(lua_State* L) noexcept {
    size_t len = 0;
    const char* path = lua_tolstring(L, 1, &len);
    if (!path || len == 0) return std::unexpected("create_mesh expects VFS path string");
    LuauVm* vm = get_vm(L);
    IScriptEngineBridge* bridge = vm->engine_bridge();
    if (!bridge) {
        lua_pushnil(L);
        return 1;
    }
    const uint32_t id = bridge->bridge_create_mesh(std::string_view(path, len));
    if (id == 0) {
        lua_pushnil(L);
        return 1;
    }
    return vm->push_resource_handle(L, vm->mesh_pool(), id, UserdataTag::MeshHandle);
}

BindResult impl_create_audio_emitter(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3)) {
        return std::unexpected("create_audio_emitter expects (x, y, z, freqHz?)");
    }
    const float x = static_cast<float>(lua_tonumber(L, 1));
    const float y = static_cast<float>(lua_tonumber(L, 2));
    const float z = static_cast<float>(lua_tonumber(L, 3));
    const float freq = lua_isnumber(L, 4) ? static_cast<float>(lua_tonumber(L, 4)) : 440.0f;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(freq)) {
        return std::unexpected("non-finite audio emitter args");
    }
    LuauVm* vm = get_vm(L);
    IScriptEngineBridge* bridge = vm->engine_bridge();
    if (!bridge) {
        lua_pushnil(L);
        return 1;
    }
    const uint32_t id = bridge->bridge_create_audio_emitter(x, y, z, freq);
    if (id == 0) {
        lua_pushnil(L);
        return 1;
    }
    return vm->push_resource_handle(L, vm->audio_pool(), id, UserdataTag::AudioClip);
}

BindResult impl_set_camera(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3) ||
        !lua_isnumber(L, 4) || !lua_isnumber(L, 5) || !lua_isnumber(L, 6)) {
        return std::unexpected("set_camera expects 6 finite numbers (px,py,pz, tx,ty,tz)");
    }
    const float vals[6] = {
        static_cast<float>(lua_tonumber(L, 1)), static_cast<float>(lua_tonumber(L, 2)),
        static_cast<float>(lua_tonumber(L, 3)), static_cast<float>(lua_tonumber(L, 4)),
        static_cast<float>(lua_tonumber(L, 5)), static_cast<float>(lua_tonumber(L, 6)),
    };
    for (float v : vals) {
        if (!std::isfinite(v)) return std::unexpected("non-finite camera coordinate");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_camera(vals[0], vals[1], vals[2], vals[3], vals[4], vals[5]);
    }
    return 0;
}

BindResult impl_set_listener(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3) ||
        !lua_isnumber(L, 4) || !lua_isnumber(L, 5) || !lua_isnumber(L, 6)) {
        return std::unexpected("set_listener expects 6 finite numbers");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_listener(
            static_cast<float>(lua_tonumber(L, 1)), static_cast<float>(lua_tonumber(L, 2)),
            static_cast<float>(lua_tonumber(L, 3)), static_cast<float>(lua_tonumber(L, 4)),
            static_cast<float>(lua_tonumber(L, 5)), static_cast<float>(lua_tonumber(L, 6)));
    }
    return 0;
}

BindResult impl_read_input(lua_State* L) noexcept {
    size_t len = 0;
    void* raw = lua_tobuffer(L, 1, &len);
    if (!raw || len < sizeof(BufferFrameHeader) + sizeof(InputPacket)) {
        return std::unexpected("read_input expects buffer >= 48 bytes");
    }
    InputPacket pkt{};
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_read_input(pkt);
    }
    BufferFrameHeader hdr;
    hdr.magic_ver = BufferFrameHeader::kMagicVer;
    hdr.count = 1u;
    hdr.layout_id = BufferFrameHeader::kLayoutInput32;
    hdr.flags = 0u;
    write_buffer_header(raw, hdr);
    std::memcpy(static_cast<std::byte*>(raw) + sizeof(BufferFrameHeader), &pkt, sizeof(InputPacket));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_draw_ui_rect(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3) || !lua_isnumber(L, 4)) {
        return std::unexpected("draw_ui_rect expects (x, y, w, h, r?, g?, b?, a?)");
    }
    const float r = lua_isnumber(L, 5) ? static_cast<float>(lua_tonumber(L, 5)) : 1.0f;
    const float g = lua_isnumber(L, 6) ? static_cast<float>(lua_tonumber(L, 6)) : 1.0f;
    const float b = lua_isnumber(L, 7) ? static_cast<float>(lua_tonumber(L, 7)) : 1.0f;
    const float a = lua_isnumber(L, 8) ? static_cast<float>(lua_tonumber(L, 8)) : 1.0f;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_draw_ui_rect(
            static_cast<float>(lua_tonumber(L, 1)), static_cast<float>(lua_tonumber(L, 2)),
            static_cast<float>(lua_tonumber(L, 3)), static_cast<float>(lua_tonumber(L, 4)),
            r, g, b, a);
    }
    return 0;
}

BindResult impl_draw_text(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3)) {
        return std::unexpected("draw_text expects (x, y, scale, text, r?, g?, b?, a?)");
    }
    size_t len = 0;
    const char* txt = lua_tolstring(L, 4, &len);
    if (!txt) return std::unexpected("draw_text expects string arg #4");
    const float r = lua_isnumber(L, 5) ? static_cast<float>(lua_tonumber(L, 5)) : 1.0f;
    const float g = lua_isnumber(L, 6) ? static_cast<float>(lua_tonumber(L, 6)) : 1.0f;
    const float b = lua_isnumber(L, 7) ? static_cast<float>(lua_tonumber(L, 7)) : 1.0f;
    const float a = lua_isnumber(L, 8) ? static_cast<float>(lua_tonumber(L, 8)) : 1.0f;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_draw_ui_text(
            static_cast<float>(lua_tonumber(L, 1)), static_cast<float>(lua_tonumber(L, 2)),
            static_cast<float>(lua_tonumber(L, 3)), std::string_view(txt, len), r, g, b, a);
    }
    return 0;
}

BindResult impl_play_animation(lua_State* L) noexcept {
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    size_t len = 0;
    const char* clip = lua_tolstring(L, 2, &len);
    if (!clip) return std::unexpected("arg #2 must be clip name");
    const float t = lua_isnumber(L, 3) ? static_cast<float>(lua_tonumber(L, 3)) : 0.0f;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_play_animation(id, std::string_view(clip, len), t);
    }
    return 0;
}

BindResult impl_add_rigidbody(lua_State* L) noexcept {
    void* raw = lua_tolightuserdatatagged(L, 1, kTagEntity);
    if (!raw) return std::unexpected("arg #1 must be an Entity handle");
    const EntityId id = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    const uint8_t shape_type = lua_isnumber(L, 2) ? static_cast<uint8_t>(lua_tonumber(L, 2)) : 1u;
    const uint8_t motion_type = lua_isnumber(L, 3) ? static_cast<uint8_t>(lua_tonumber(L, 3)) : 1u;
    const float hx = lua_isnumber(L, 4) ? static_cast<float>(lua_tonumber(L, 4)) : 0.5f;
    const float hy = lua_isnumber(L, 5) ? static_cast<float>(lua_tonumber(L, 5)) : 0.5f;
    const float hz = lua_isnumber(L, 6) ? static_cast<float>(lua_tonumber(L, 6)) : 0.5f;
    const float mass = lua_isnumber(L, 7) ? static_cast<float>(lua_tonumber(L, 7)) : 1.0f;
    const bool is_sensor = lua_isboolean(L, 8) && lua_toboolean(L, 8) != 0;
    uint32_t body_id = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        body_id = bridge->bridge_add_rigidbody(id, shape_type, motion_type, hx, hy, hz, mass, is_sensor);
    }
    lua_pushnumber(L, static_cast<double>(body_id));
    return 1;
}

BindResult impl_apply_impulse(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3) || !lua_isnumber(L, 4)) {
        return std::unexpected("apply_impulse expects (bodyId, ix, iy, iz)");
    }
    const uint32_t body_id = static_cast<uint32_t>(lua_tonumber(L, 1));
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_apply_impulse(body_id,
                                     static_cast<float>(lua_tonumber(L, 2)),
                                     static_cast<float>(lua_tonumber(L, 3)),
                                     static_cast<float>(lua_tonumber(L, 4)));
    }
    return 0;
}

BindResult impl_set_velocity(lua_State* L) noexcept {
    if (!lua_isnumber(L, 1) || !lua_isnumber(L, 2) || !lua_isnumber(L, 3) || !lua_isnumber(L, 4)) {
        return std::unexpected("set_velocity expects (bodyId, vx, vy, vz)");
    }
    const uint32_t body_id = static_cast<uint32_t>(lua_tonumber(L, 1));
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_velocity(body_id,
                                    static_cast<float>(lua_tonumber(L, 2)),
                                    static_cast<float>(lua_tonumber(L, 3)),
                                    static_cast<float>(lua_tonumber(L, 4)));
    }
    return 0;
}

BindResult impl_poll_collisions(lua_State* L) noexcept {
    size_t out_len = 0;
    void* out_raw = lua_tobuffer(L, 1, &out_len);
    if (!out_raw || out_len < sizeof(BufferFrameHeader)) {
        return std::unexpected("poll_collisions expects buffer with at least 16 bytes");
    }
    const size_t max_pkts = (out_len - sizeof(BufferFrameHeader)) / sizeof(CollisionPacket);
    auto* pkts = reinterpret_cast<CollisionPacket*>(static_cast<std::byte*>(out_raw) + sizeof(BufferFrameHeader));
    uint32_t written = 0;
    if (auto* bridge = get_vm(L)->engine_bridge(); bridge && max_pkts > 0) {
        written = bridge->bridge_poll_collisions(std::span<CollisionPacket>(pkts, max_pkts));
    }
    BufferFrameHeader hdr{};
    hdr.count = written;
    hdr.layout_id = BufferFrameHeader::kLayoutCollision32;
    write_buffer_header(out_raw, hdr);
    lua_pushnumber(L, static_cast<double>(written));
    return 1;
}

// Capability Object callbacks (only injected when capability is granted in manifest)
BindResult impl_cap_cloud_write(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    if (!vm->has_capability("cloud_save")) return std::unexpected("capability cloud_save revoked");
    size_t klen = 0;
    const char* key = lua_tolstring(L, 1, &klen);
    if (!key) return std::unexpected("cloud_save.write expects string key");
    size_t blen = 0;
    const void* ptr = lua_tobuffer(L, 2, &blen);
    if (!ptr) {
        ptr = lua_tolstring(L, 2, &blen);
    }
    if (!ptr) return std::unexpected("cloud_save.write expects string or buffer payload");
    bool ok = false;
    if (auto* bridge = vm->engine_bridge()) {
        ok = bridge->bridge_cloud_write(std::string_view(key, klen),
                                        std::span<const std::byte>(static_cast<const std::byte*>(ptr), blen));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_cap_cloud_read(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    if (!vm->has_capability("cloud_save")) return std::unexpected("capability cloud_save revoked");
    size_t klen = 0;
    const char* key = lua_tolstring(L, 1, &klen);
    if (!key) return std::unexpected("cloud_save.read expects string key");
    std::vector<std::byte> out;
    if (auto* bridge = vm->engine_bridge(); !bridge || !bridge->bridge_cloud_read(std::string_view(key, klen), out)) {
        lua_pushnil(L);
        return 1;
    }
    void* buf = lua_newbuffer(L, out.size());
    if (!out.empty()) {
        std::memcpy(buf, out.data(), out.size());
    }
    return 1;
}

BindResult impl_cap_leaderboard_submit(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    if (!vm->has_capability("leaderboard")) return std::unexpected("capability leaderboard revoked");
    size_t blen = 0;
    const char* board = lua_tolstring(L, 1, &blen);
    if (!board || !lua_isnumber(L, 2)) return std::unexpected("leaderboard.submit expects (board, score)");
    const int64_t score = static_cast<int64_t>(lua_tonumber(L, 2));
    bool ok = false;
    if (auto* bridge = vm->engine_bridge()) {
        ok = bridge->bridge_leaderboard_submit(std::string_view(board, blen), score);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_cap_iap_purchase(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    if (!vm->has_capability("iap")) return std::unexpected("capability iap revoked");
    size_t slen = 0;
    const char* sku = lua_tolstring(L, 1, &slen);
    if (!sku) return std::unexpected("iap.purchase expects sku string");
    bool ok = false;
    if (auto* bridge = vm->engine_bridge()) {
        ok = bridge->bridge_iap_purchase(std::string_view(sku, slen));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_cap_net_send(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    if (!vm->has_capability("multiplayer")) return std::unexpected("capability multiplayer revoked");
    size_t clen = 0;
    const char* ch = lua_tolstring(L, 1, &clen);
    if (!ch) return std::unexpected("multiplayer.send expects channel string");
    size_t plen = 0;
    const void* payload = lua_tobuffer(L, 2, &plen);
    if (!payload) payload = lua_tolstring(L, 2, &plen);
    if (!payload) return std::unexpected("multiplayer.send expects payload buffer or string");
    bool ok = false;
    if (auto* bridge = vm->engine_bridge()) {
        ok = bridge->bridge_net_send(std::string_view(ch, clen),
                                     std::span<const std::byte>(static_cast<const std::byte*>(payload), plen));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

// Memory-DoS caps on stdlib amplification builtins (string.rep / table.sort / table.concat)
int safe_string_rep(lua_State* L) noexcept {
    size_t slen = 0;
    (void)luaL_checklstring(L, 1, &slen);
    const int n = luaL_checkinteger(L, 2);
    size_t sep_len = 0;
    if (!lua_isnoneornil(L, 3)) {
        (void)luaL_checklstring(L, 3, &sep_len);
    }
    LuauVm* vm = get_vm(L);
    const size_t max_bytes = vm ? vm->config().max_string_rep_bytes : (4ULL * 1024ULL * 1024ULL);
    if (n > 0) {
        const size_t n_sz = static_cast<size_t>(n);
        if (slen > max_bytes || sep_len > max_bytes ||
            (slen > 0 && n_sz > max_bytes / slen) ||
            (sep_len > 0 && n_sz > 1 && (n_sz - 1) > max_bytes / sep_len) ||
            (n_sz * slen + (n_sz > 0 ? (n_sz - 1) * sep_len : 0)) > max_bytes) {
            luaL_error(L, "string.rep output exceeds sandbox max_string_rep_bytes");
        }
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

int safe_table_sort(lua_State* L) noexcept {
    luaL_checktype(L, 1, LUA_TTABLE);
    LuauVm* vm = get_vm(L);
    const int max_len = vm ? vm->config().max_table_sort_len : 262144;
    if (lua_objlen(L, 1) > max_len) {
        luaL_error(L, "table.sort length exceeds sandbox limit");
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 0);
    return 0;
}

int safe_table_concat(lua_State* L) noexcept {
    luaL_checktype(L, 1, LUA_TTABLE);
    LuauVm* vm = get_vm(L);
    const int max_len = vm ? vm->config().max_table_sort_len : 262144;
    if (lua_objlen(L, 1) > max_len) {
        luaL_error(L, "table.concat length exceeds sandbox limit");
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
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
    std::span<const std::byte> exec_span;
    if (is_bytecode) {
        bytecode = std::move(*mod_res);
        if (vm->config().require_signed_bytecode) {
            auto verified = LuauVm::verify_signed_bytecode(vm->config().bytecode_hmac_key, bytecode);
            if (!verified) {
                return std::unexpected("unsigned or tampered module bytecode");
            }
            exec_span = *verified;
        } else {
            exec_span = bytecode;
        }
    } else {
        auto comp = LuauVm::compile_source(
            std::string_view(reinterpret_cast<const char*>(mod_res->data()), mod_res->size()), 1);
        if (!comp) {
            return std::unexpected("failed to compile module");
        }
        bytecode = std::move(*comp);
        exec_span = bytecode;
    }

    lua_State* mod_thread = lua_newthread(L);
    luaL_sandboxthread(mod_thread);
    lua_singlestep(mod_thread, 0); // nested require threads never own debug stepping

    const std::string chunk_name = "@" + mod_name;
    const int load_rc = luau_load(
        mod_thread,
        chunk_name.c_str(),
        reinterpret_cast<const char*>(exec_span.data()),
        exec_span.size(),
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

// ---------------- M1 Luau-First bindings ----------------

bool read_f32(lua_State* L, int idx, float& out) noexcept {
    int ok = 0;
    const double v = lua_tonumberx(L, idx, &ok);
    if (!ok || !std::isfinite(v)) return false;
    out = static_cast<float>(v);
    return true;
}

bool read_opt_f32(lua_State* L, int idx, float fallback, float& out) noexcept {
    if (lua_isnoneornil(L, idx)) {
        out = fallback;
        return true;
    }
    return read_f32(L, idx, out);
}

bool read_entity_arg(lua_State* L, int idx, EntityId& out) noexcept {
    void* raw = lua_tolightuserdatatagged(L, idx, kTagEntity);
    if (!raw) return false;
    out = EntityId::from_bits(reinterpret_cast<uintptr_t>(raw));
    return true;
}

bool read_material_args(lua_State* L, RenderMaterial& m) noexcept {
    return read_f32(L, 2, m.base_color.x) && read_f32(L, 3, m.base_color.y) && read_f32(L, 4, m.base_color.z) &&
           read_opt_f32(L, 5, 0.42f, m.roughness) && read_opt_f32(L, 6, 0.25f, m.metallic) &&
           read_opt_f32(L, 7, 0.0f, m.emissive.x) && read_opt_f32(L, 8, 0.0f, m.emissive.y) &&
           read_opt_f32(L, 9, 0.0f, m.emissive.z) && read_opt_f32(L, 10, 1.0f, m.alpha);
}

void set_table_number(lua_State* L, const char* key, double value) noexcept {
    lua_pushnumber(L, value);
    lua_setfield(L, -2, key);
}

BindResult impl_add_material(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    EntityId id;
    if (!read_entity_arg(L, 1, id)) return std::unexpected("arg #1 must be an Entity handle");
    if (!vm->world().is_alive_or_reserved(id)) return std::unexpected("invalid or dead entity");
    RenderMaterial m{};
    if (!read_material_args(L, m)) {
        return std::unexpected("add_material expects finite (r, g, b, roughness?, metallic?, er?, eg?, eb?, alpha?)");
    }
    vm->world().commands().defer_add<RenderMaterial>(id, m);
    return 0;
}

BindResult impl_set_material(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    EntityId id;
    if (!read_entity_arg(L, 1, id)) return std::unexpected("arg #1 must be an Entity handle");
    if (!vm->world().is_alive_or_reserved(id)) return std::unexpected("invalid or dead entity");
    RenderMaterial m{};
    if (!read_material_args(L, m)) {
        return std::unexpected("set_material expects finite (r, g, b, roughness?, metallic?, er?, eg?, eb?, alpha?)");
    }
    if (RenderMaterial* cur = vm->world().try_get_mut<RenderMaterial>(id)) {
        m.bone_index = cur->bone_index;
        *cur = m;
    } else {
        vm->world().commands().defer_add<RenderMaterial>(id, m);
    }
    return 0;
}

BindResult impl_set_scale(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    EntityId id;
    if (!read_entity_arg(L, 1, id)) return std::unexpected("arg #1 must be an Entity handle");
    Vec3 s{};
    if (!read_f32(L, 2, s.x) || !read_f32(L, 3, s.y) || !read_f32(L, 4, s.z)) {
        return std::unexpected("set_scale expects finite (sx, sy, sz)");
    }
    Transform* t = vm->world().try_get_mut<Transform>(id);
    if (!t) return std::unexpected("entity missing Transform");
    t->scale = s;
    t->dirty = 1;
    return 0;
}

BindResult impl_set_rotation(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    EntityId id;
    if (!read_entity_arg(L, 1, id)) return std::unexpected("arg #1 must be an Entity handle");
    Quat q{};
    if (!read_f32(L, 2, q.x) || !read_f32(L, 3, q.y) || !read_f32(L, 4, q.z) || !read_f32(L, 5, q.w)) {
        return std::unexpected("set_rotation expects finite (qx, qy, qz, qw)");
    }
    Transform* t = vm->world().try_get_mut<Transform>(id);
    if (!t) return std::unexpected("entity missing Transform");
    t->rotation = q.normalized();
    t->dirty = 1;
    return 0;
}

BindResult impl_add_light(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    EntityId id;
    if (!read_entity_arg(L, 1, id)) return std::unexpected("arg #1 must be an Entity handle");
    if (!vm->world().is_alive_or_reserved(id)) return std::unexpected("invalid or dead entity");
    LightComponent lc{};
    if (!read_f32(L, 2, lc.color.x) || !read_f32(L, 3, lc.color.y) || !read_f32(L, 4, lc.color.z) ||
        !read_opt_f32(L, 5, 1.0f, lc.intensity) || !read_opt_f32(L, 6, 10.0f, lc.radius)) {
        return std::unexpected("add_light expects finite (r, g, b, intensity?, radius?)");
    }
    vm->world().commands().defer_add<LightComponent>(id, lc);
    return 0;
}

BindResult impl_remove_light(lua_State* L) noexcept {
    LuauVm* vm = get_vm(L);
    EntityId id;
    if (!read_entity_arg(L, 1, id)) return std::unexpected("arg #1 must be an Entity handle");
    vm->world().commands().defer_remove<LightComponent>(id);
    return 0;
}

BindResult impl_emit_particles(lua_State* L) noexcept {
    float x = 0.0f, y = 0.0f, z = 0.0f, r = 0.0f, g = 0.0f, b = 0.0f;
    float speed_min = 0.0f, speed_max = 0.0f, size = 0.0f, life = 0.0f;
    if (!read_f32(L, 1, x) || !read_f32(L, 2, y) || !read_f32(L, 3, z) ||
        !read_f32(L, 5, r) || !read_f32(L, 6, g) || !read_f32(L, 7, b) ||
        !read_f32(L, 8, speed_min) || !read_f32(L, 9, speed_max) ||
        !read_opt_f32(L, 10, 0.14f, size) || !read_opt_f32(L, 11, 0.85f, life)) {
        return std::unexpected(
            "emit_particles expects finite (x, y, z, count, r, g, b, speedMin, speedMax, size?, life?)");
    }
    int ok = 0;
    const double count = lua_tonumberx(L, 4, &ok);
    if (!ok || count < 0.0 || count > 65536.0) return std::unexpected("particle count out of range");
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_emit_particles(x, y, z, static_cast<uint32_t>(count), r, g, b,
                                      speed_min, speed_max, size, life);
    }
    return 0;
}

BindResult impl_particle_shockwave(lua_State* L) noexcept {
    float x = 0.0f, y = 0.0f, z = 0.0f, radius = 0.0f, strength = 0.0f;
    if (!read_f32(L, 1, x) || !read_f32(L, 2, y) || !read_f32(L, 3, z) ||
        !read_f32(L, 4, radius) || !read_f32(L, 5, strength)) {
        return std::unexpected("particle_shockwave expects finite (x, y, z, radius, strength)");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_particle_shockwave(x, y, z, radius, strength);
    }
    return 0;
}

BindResult impl_particle_count(lua_State* L) noexcept {
    uint32_t n = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) n = bridge->bridge_particle_count();
    lua_pushnumber(L, static_cast<double>(n));
    return 1;
}

BindResult impl_submit_light(lua_State* L) noexcept {
    float x = 0.0f, y = 0.0f, z = 0.0f, radius = 0.0f, r = 0.0f, g = 0.0f, b = 0.0f, intensity = 0.0f;
    if (!read_f32(L, 1, x) || !read_f32(L, 2, y) || !read_f32(L, 3, z) || !read_f32(L, 4, radius) ||
        !read_f32(L, 5, r) || !read_f32(L, 6, g) || !read_f32(L, 7, b) || !read_f32(L, 8, intensity)) {
        return std::unexpected("submit_light expects finite (x, y, z, radius, r, g, b, intensity)");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_submit_light(x, y, z, radius, r, g, b, intensity);
    }
    return 0;
}

BindResult impl_set_dir_light(lua_State* L) noexcept {
    float dx = 0.0f, dy = 0.0f, dz = 0.0f, r = 0.0f, g = 0.0f, b = 0.0f, intensity = 0.0f;
    if (!read_f32(L, 1, dx) || !read_f32(L, 2, dy) || !read_f32(L, 3, dz) ||
        !read_f32(L, 4, r) || !read_f32(L, 5, g) || !read_f32(L, 6, b) || !read_f32(L, 7, intensity)) {
        return std::unexpected("set_dir_light expects finite (dx, dy, dz, r, g, b, intensity)");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_dir_light(dx, dy, dz, r, g, b, intensity);
    }
    return 0;
}

BindResult impl_set_post_fx(lua_State* L) noexcept {
    float exposure = 0.0f, bloom = 0.0f, ssr = 0.0f, ibl = 0.0f;
    if (!read_f32(L, 1, exposure) || !read_f32(L, 2, bloom) || !read_f32(L, 3, ssr) || !read_f32(L, 4, ibl)) {
        return std::unexpected("set_post_fx expects finite (exposure, bloom, ssr, ibl)");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_post_fx(exposure, bloom, ssr, ibl);
    }
    return 0;
}

BindResult impl_set_shockwave_fx(lua_State* L) noexcept {
    float uv_x = 0.0f, uv_y = 0.0f, radius = 0.0f, strength = 0.0f;
    if (!read_f32(L, 1, uv_x) || !read_f32(L, 2, uv_y) || !read_f32(L, 3, radius) || !read_f32(L, 4, strength)) {
        return std::unexpected("set_shockwave_fx expects finite (uvX, uvY, radius, strength)");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_shockwave_fx(uv_x, uv_y, radius, strength);
    }
    return 0;
}

BindResult impl_set_chromatic(lua_State* L) noexcept {
    float amount = 0.0f;
    if (!read_f32(L, 1, amount)) return std::unexpected("set_chromatic expects a finite amount");
    if (auto* bridge = get_vm(L)->engine_bridge()) bridge->bridge_set_chromatic(amount);
    return 0;
}

BindResult impl_set_clear_color(lua_State* L) noexcept {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    if (!read_f32(L, 1, r) || !read_f32(L, 2, g) || !read_f32(L, 3, b) || !read_opt_f32(L, 4, 1.0f, a)) {
        return std::unexpected("set_clear_color expects finite (r, g, b, a?)");
    }
    if (auto* bridge = get_vm(L)->engine_bridge()) bridge->bridge_set_clear_color(r, g, b, a);
    return 0;
}

BindResult impl_set_debug_view(lua_State* L) noexcept {
    int ok = 0;
    const double mode = lua_tonumberx(L, 1, &ok);
    if (!ok || mode < 0.0 || mode > 5.0) return std::unexpected("set_debug_view expects mode 0..5");
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_debug_view(static_cast<uint32_t>(mode));
    }
    return 0;
}

BindResult impl_set_time_scale(lua_State* L) noexcept {
    float scale = 1.0f;
    if (!read_f32(L, 1, scale) || scale < 0.0f) return std::unexpected("set_time_scale expects a finite scale >= 0");
    if (auto* bridge = get_vm(L)->engine_bridge()) bridge->bridge_set_time_scale(scale);
    return 0;
}

BindResult impl_time(lua_State* L) noexcept {
    double t = 0.0;
    if (auto* bridge = get_vm(L)->engine_bridge()) t = bridge->bridge_time();
    lua_pushnumber(L, t);
    return 1;
}

BindResult impl_play_sound(lua_State* L) noexcept {
    size_t len = 0;
    const char* path = lua_tolstring(L, 1, &len);
    if (!path || len == 0) return std::unexpected("play_sound expects a VFS path string");
    float x = 0.0f, y = 0.0f, z = 0.0f, gain = 1.0f;
    if (!read_f32(L, 2, x) || !read_f32(L, 3, y) || !read_f32(L, 4, z) || !read_opt_f32(L, 5, 1.0f, gain)) {
        return std::unexpected("play_sound expects finite (vfsPath, x, y, z, gain?)");
    }
    uint32_t emitter = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        emitter = bridge->bridge_play_sound(std::string_view(path, len), x, y, z, gain);
    }
    lua_pushnumber(L, static_cast<double>(emitter));
    return 1;
}

BindResult impl_play_tone(lua_State* L) noexcept {
    float x = 0.0f, y = 0.0f, z = 0.0f, freq = 0.0f, duration = 0.25f, gain = 1.0f;
    if (!read_f32(L, 1, x) || !read_f32(L, 2, y) || !read_f32(L, 3, z) || !read_f32(L, 4, freq) ||
        !read_opt_f32(L, 5, 0.25f, duration) || !read_opt_f32(L, 6, 1.0f, gain)) {
        return std::unexpected("play_tone expects finite (x, y, z, freqHz, durationSec?, gain?)");
    }
    uint32_t emitter = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        emitter = bridge->bridge_play_tone(x, y, z, freq, duration, gain);
    }
    lua_pushnumber(L, static_cast<double>(emitter));
    return 1;
}

BindResult impl_set_bus_volume(lua_State* L) noexcept {
    int ok = 0;
    const double bus = lua_tonumberx(L, 1, &ok);
    if (!ok || bus < 0.0 || bus > 3.0) return std::unexpected("set_bus_volume expects bus 0..3");
    float volume = 1.0f;
    if (!read_f32(L, 2, volume)) return std::unexpected("set_bus_volume expects a finite volume");
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_set_bus_volume(static_cast<uint32_t>(bus), volume);
    }
    return 0;
}

BindResult impl_load_scene(lua_State* L) noexcept {
    size_t len = 0;
    const char* path = lua_tolstring(L, 1, &len);
    if (!path || len == 0) return std::unexpected("load_scene expects a VFS path string");
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_load_scene(std::string_view(path, len), false);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_switch_scene(lua_State* L) noexcept {
    size_t len = 0;
    const char* path = lua_tolstring(L, 1, &len);
    if (!path || len == 0) return std::unexpected("switch_scene expects a VFS path string");
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_load_scene(std::string_view(path, len), true);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_unload_scene(lua_State* L) noexcept {
    size_t len = 0;
    const char* name = lua_tolstring(L, 1, &len);
    if (!name || len == 0) return std::unexpected("unload_scene expects a scene name string");
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_unload_scene(std::string_view(name, len));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_instantiate_prefab(lua_State* L) noexcept {
    size_t len = 0;
    const char* path = lua_tolstring(L, 1, &len);
    if (!path || len == 0) return std::unexpected("instantiate_prefab expects a VFS path string");
    float x = 0.0f, y = 0.0f, z = 0.0f;
    if (!read_f32(L, 2, x) || !read_f32(L, 3, y) || !read_f32(L, 4, z)) {
        return std::unexpected("instantiate_prefab expects finite (vfsPath, x, y, z)");
    }
    uint32_t count = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        count = bridge->bridge_instantiate_prefab(std::string_view(path, len), x, y, z);
    }
    lua_pushnumber(L, static_cast<double>(count));
    return 1;
}

BindResult impl_input(lua_State* L) noexcept {
    InputStatePacket pkt{};
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) ok = bridge->bridge_read_input_state(pkt);
    lua_createtable(L, 0, 9);
    set_table_number(L, "move_x", pkt.move_x);
    set_table_number(L, "move_y", pkt.move_y);
    set_table_number(L, "look_dx", pkt.look_dx);
    set_table_number(L, "look_dy", pkt.look_dy);
    set_table_number(L, "mouse_x", pkt.mouse_x);
    set_table_number(L, "mouse_y", pkt.mouse_y);
    set_table_number(L, "buttons", static_cast<double>(pkt.buttons));
    set_table_number(L, "pressed", static_cast<double>(pkt.pressed));
    set_table_number(L, "viz", static_cast<double>(pkt.viz_mode_key));
    lua_pushboolean(L, ok ? 1 : 0);
    return 2;
}

BindResult impl_action(lua_State* L) noexcept {
    size_t len = 0;
    const char* name = lua_tolstring(L, 1, &len);
    if (!name || len == 0) return std::unexpected("action expects an action name string");
    float axis = 0.0f;
    bool down = false;
    bool pressed = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        (void)bridge->bridge_action_state(std::string_view(name, len), axis, down, pressed);
    }
    lua_pushnumber(L, static_cast<double>(axis));
    lua_pushboolean(L, down ? 1 : 0);
    lua_pushboolean(L, pressed ? 1 : 0);
    return 3;
}

BindResult impl_viewport(lua_State* L) noexcept {
    uint32_t w = 0;
    uint32_t h = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) bridge->bridge_viewport(w, h);
    lua_pushnumber(L, static_cast<double>(w));
    lua_pushnumber(L, static_cast<double>(h));
    return 2;
}

BindResult impl_set_mouse_capture(lua_State* L) noexcept {
    if (!lua_isboolean(L, 1)) return std::unexpected("set_mouse_capture expects a boolean");
    const bool enabled = lua_toboolean(L, 1) != 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) bridge->bridge_set_mouse_capture(enabled);
    return 0;
}

BindResult impl_dev_flag(lua_State* L) noexcept {
    size_t len = 0;
    const char* name = lua_tolstring(L, 1, &len);
    if (!name || len == 0) return std::unexpected("dev_flag expects a flag name string");

    char buf[128];
    size_t n = 0;
    bool found = false;
    {
        std::string value;
        if (auto* bridge = get_vm(L)->engine_bridge()) {
            found = bridge->bridge_dev_flag(std::string_view(name, len), value);
        }
        if (found) {
            n = std::min(value.size(), sizeof(buf) - 1);
            std::memcpy(buf, value.data(), n);
        }
    } // std::string destroyed before any Lua API call that may longjmp
    if (!found) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, buf, n);
    return 1;
}

// ---------------------------------------------------------------------------
// Localization / i18n bindings: set_locale, get_locale, register_locale,
// locales, load_catalog, tr, measure_text.
// ---------------------------------------------------------------------------

BindResult impl_set_locale(lua_State* L) noexcept {
    size_t len = 0;
    const char* locale = lua_tolstring(L, 1, &len);
    if (!locale || len == 0) return std::unexpected("set_locale expects a locale string");
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_set_locale(std::string_view(locale, len));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_get_locale(lua_State* L) noexcept {
    char buf[64];
    size_t n = 0;
    {
        std::string out;
        if (auto* bridge = get_vm(L)->engine_bridge(); bridge && bridge->bridge_get_locale(out)) {
            n = std::min(out.size(), sizeof(buf) - 1);
            std::memcpy(buf, out.data(), n);
        } else {
            const char* fallback = "en-US";
            n = std::strlen(fallback);
            std::memcpy(buf, fallback, n);
        }
    } // std::string destroyed before any Lua API call that may longjmp
    lua_pushlstring(L, buf, n);
    return 1;
}

BindResult impl_register_locale(lua_State* L) noexcept {
    size_t clen = 0;
    size_t nlen = 0;
    const char* code = lua_tolstring(L, 1, &clen);
    if (!code || clen == 0) return std::unexpected("register_locale expects a locale code string");
    const char* name = lua_tolstring(L, 2, &nlen);
    if (!name) return std::unexpected("register_locale expects a display-name string");
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bridge->bridge_register_locale(std::string_view(code, clen), std::string_view(name, nlen));
    }
    return 0;
}

BindResult impl_locales(lua_State* L) noexcept {
    std::vector<std::string> codes;
    std::vector<std::string> names;
    uint32_t count = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        count = bridge->bridge_locales(codes, names);
    }
    const size_t n = std::min<size_t>(count, std::min(codes.size(), names.size()));
    lua_createtable(L, static_cast<int>(n), 0);
    for (size_t i = 0; i < n; ++i) {
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, codes[i].data(), codes[i].size());
        lua_setfield(L, -2, "code");
        lua_pushlstring(L, names[i].data(), names[i].size());
        lua_setfield(L, -2, "name");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

BindResult impl_load_catalog(lua_State* L) noexcept {
    size_t llen = 0;
    const char* locale = lua_tolstring(L, 1, &llen);
    if (!locale || llen == 0) {
        return std::unexpected("load_catalog expects (locale: string, catalog: {[string]: string})");
    }
    if (!lua_istable(L, 2)) return std::unexpected("load_catalog expects a table as arg #2");
    char loc_buf[64];
    const size_t loc_n = std::min(llen, sizeof(loc_buf) - 1);
    std::memcpy(loc_buf, locale, loc_n);
    auto* bridge = get_vm(L)->engine_bridge();
    uint32_t count = 0;
    lua_pushnil(L);
    while (lua_next(L, 2) != 0) {
        // key at -2, value at -1
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
            size_t klen = 0;
            size_t vlen = 0;
            const char* k = lua_tolstring(L, -2, &klen);
            const char* v = lua_tolstring(L, -1, &vlen);
            if (bridge && k && v && klen > 0) {
                count += bridge->bridge_add_catalog_entry(
                    std::string_view(loc_buf, loc_n), std::string_view(k, klen),
                    std::string_view(v, vlen));
            }
        }
        lua_pop(L, 1);
    }
    lua_pushnumber(L, static_cast<double>(count));
    return 1;
}

BindResult impl_translate(lua_State* L) noexcept {
    size_t len = 0;
    const char* key = lua_tolstring(L, 1, &len);
    if (!key || len == 0) return std::unexpected("tr expects a key string");
    // Scratch buffer kept alive across lua_pushlstring (which may longjmp on OOM).
    static thread_local std::string scratch;
    scratch.clear();
    bool found = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        found = bridge->bridge_translate(std::string_view(key, len), scratch);
    }
    if (!found) {
        lua_pushlstring(L, key, len);
        return 1;
    }
    lua_pushlstring(L, scratch.data(), scratch.size());
    return 1;
}

BindResult impl_measure_text(lua_State* L) noexcept {
    size_t len = 0;
    const char* text = lua_tolstring(L, 1, &len);
    if (!text) return std::unexpected("measure_text expects a string");
    double scale = 1.0;
    if (!lua_isnoneornil(L, 2)) {
        if (!lua_isnumber(L, 2)) return std::unexpected("measure_text expects a numeric scale");
        scale = lua_tonumber(L, 2);
    }
    float width = 0.0f;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        width = bridge->bridge_measure_text(std::string_view(text, len), static_cast<float>(scale));
    }
    if (!(width > 0.0f)) {
        // Conservative fallback matching the legacy built-in atlas estimate (7.2 px per byte).
        width = static_cast<float>(len) * 7.2f * static_cast<float>(scale);
    }
    lua_pushnumber(L, static_cast<double>(width));
    return 1;
}

BindResult impl_navmesh_build(lua_State* L) noexcept {
    float width_f = 0.0f, depth_f = 0.0f, cell = 0.0f;
    if (!read_f32(L, 1, width_f) || !read_f32(L, 2, depth_f) || !read_f32(L, 3, cell)) {
        return std::unexpected("navmesh_build expects (width, depth, cellSize, blocked, originX?, originZ?)");
    }
    if (width_f < 1.0f || depth_f < 1.0f || width_f > 512.0f || depth_f > 512.0f || cell <= 0.0f) {
        return std::unexpected("navmesh_build invalid dimensions/cell size");
    }
    size_t len = 0;
    const char* blocked = lua_tolstring(L, 4, &len);
    if (!blocked) return std::unexpected("navmesh_build expects a blocked-cell string");
    float ox = 0.0f, oz = 0.0f;
    if (!read_opt_f32(L, 5, 0.0f, ox) || !read_opt_f32(L, 6, 0.0f, oz)) {
        return std::unexpected("navmesh_build expects finite origin coordinates");
    }
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_navmesh_build(static_cast<uint32_t>(width_f), static_cast<uint32_t>(depth_f),
                                          cell, ox, oz, std::string_view(blocked, len));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_navmesh_clear(lua_State* L) noexcept {
    if (auto* bridge = get_vm(L)->engine_bridge()) bridge->bridge_navmesh_clear();
    return 0;
}

BindResult impl_navmesh_has(lua_State* L) noexcept {
    bool has = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) has = bridge->bridge_navmesh_has();
    lua_pushboolean(L, has ? 1 : 0);
    return 1;
}

BindResult impl_navmesh_walkable(lua_State* L) noexcept {
    float x = 0.0f, z = 0.0f;
    if (!read_f32(L, 1, x) || !read_f32(L, 2, z)) {
        return std::unexpected("navmesh_walkable expects finite (x, z)");
    }
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) ok = bridge->bridge_navmesh_walkable(x, z);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_navmesh_path(lua_State* L) noexcept {
    float sx = 0.0f, sy = 0.0f, sz = 0.0f, tx = 0.0f, ty = 0.0f, tz = 0.0f;
    if (!read_f32(L, 1, sx) || !read_f32(L, 2, sy) || !read_f32(L, 3, sz) ||
        !read_f32(L, 4, tx) || !read_f32(L, 5, ty) || !read_f32(L, 6, tz)) {
        return std::unexpected("navmesh_path expects finite (sx, sy, sz, tx, ty, tz)");
    }
    constexpr uint32_t kMaxPoints = 64;
    float points[kMaxPoints * 3]{};
    uint32_t count = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        count = bridge->bridge_navmesh_find_path(sx, sy, sz, tx, ty, tz,
                                                 std::span<float>(points, kMaxPoints * 3), kMaxPoints);
    }
    if (count == 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(count), 0);
    for (uint32_t i = 0; i < count; ++i) {
        lua_createtable(L, 0, 3);
        set_table_number(L, "x", static_cast<double>(points[i * 3u + 0u]));
        set_table_number(L, "y", static_cast<double>(points[i * 3u + 1u]));
        set_table_number(L, "z", static_cast<double>(points[i * 3u + 2u]));
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

BindResult impl_net_host(lua_State* L) noexcept {
    float port_f = 0.0f;
    if (!read_f32(L, 1, port_f) || port_f < 0.0f || port_f > 65535.0f) {
        return std::unexpected("net_host expects port 0..65535");
    }
    uint16_t bound = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bound = bridge->bridge_net_host(static_cast<uint16_t>(port_f));
    }
    lua_pushnumber(L, static_cast<double>(bound));
    return 1;
}

BindResult impl_net_host_ws(lua_State* L) noexcept {
    float port_f = 0.0f;
    if (!read_f32(L, 1, port_f) || port_f < 0.0f || port_f > 65535.0f) {
        return std::unexpected("net_host_ws expects port 0..65535");
    }
    uint16_t bound = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        bound = bridge->bridge_net_host_ws(static_cast<uint16_t>(port_f));
    }
    lua_pushnumber(L, static_cast<double>(bound));
    return 1;
}

BindResult impl_net_join(lua_State* L) noexcept {
    size_t len = 0;
    const char* url = lua_tolstring(L, 1, &len);
    if (!url || len == 0) return std::unexpected("net_join expects an address string");
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_net_join(std::string_view(url, len));
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_net_disconnect(lua_State* L) noexcept {
    if (auto* bridge = get_vm(L)->engine_bridge()) bridge->bridge_net_disconnect();
    return 0;
}

BindResult impl_net_send_input(lua_State* L) noexcept {
    float mx = 0.0f, mz = 0.0f;
    if (!read_f32(L, 1, mx) || !read_f32(L, 2, mz)) {
        return std::unexpected("net_send_input expects finite (move_x, move_z)");
    }
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_net_send_input(mx, mz);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_net_connected(lua_State* L) noexcept {
    bool connected = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) connected = bridge->bridge_net_connected();
    lua_pushboolean(L, connected ? 1 : 0);
    return 1;
}

BindResult impl_net_local_id(lua_State* L) noexcept {
    uint64_t id = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) id = bridge->bridge_net_local_id();
    lua_pushnumber(L, static_cast<double>(id));
    return 1;
}

BindResult impl_net_players(lua_State* L) noexcept {
    NetPlayerPacket players[64]{};
    uint32_t count = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        count = bridge->bridge_net_players(std::span<NetPlayerPacket>(players, 64));
    }
    if (count > 64) count = 64;
    lua_createtable(L, static_cast<int>(count), 0);
    for (uint32_t i = 0; i < count; ++i) {
        lua_createtable(L, 0, 6);
        set_table_number(L, "id", static_cast<double>(players[i].peer_id));
        set_table_number(L, "x", static_cast<double>(players[i].position[0]));
        set_table_number(L, "y", static_cast<double>(players[i].position[1]));
        set_table_number(L, "z", static_cast<double>(players[i].position[2]));
        set_table_number(L, "score", static_cast<double>(players[i].score));
        set_table_number(L, "seq", static_cast<double>(players[i].last_input_seq));
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

BindResult impl_material(lua_State* L) noexcept {
    size_t len = 0;
    const char* name = lua_tolstring(L, 1, &len);
    if (!name || len == 0) return std::unexpected("material expects a material name string");
    uint32_t id = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        id = bridge->bridge_material(std::string_view(name, len));
    }
    lua_pushnumber(L, static_cast<double>(id));
    return 1;
}

BindResult impl_animator_create(lua_State* L) noexcept {
    uint32_t id = 0;
    if (auto* bridge = get_vm(L)->engine_bridge()) id = bridge->bridge_animator_create();
    lua_pushnumber(L, static_cast<double>(id));
    return 1;
}

BindResult impl_animator_add_state(lua_State* L) noexcept {
    int ok1 = 0;
    const lua_Integer id = lua_tointegerx(L, 1, &ok1);
    if (!ok1 || id <= 0) return std::unexpected("animator_add_state expects a valid animator id");
    size_t state_len = 0;
    size_t clip_len = 0;
    const char* state = lua_tolstring(L, 2, &state_len);
    const char* clip = lua_tolstring(L, 3, &clip_len);
    if (!state || state_len == 0 || !clip || clip_len == 0) {
        return std::unexpected("animator_add_state expects (animatorId, state, clipVfsPath, speed?, loop?)");
    }
    float speed = 1.0f;
    if (!read_opt_f32(L, 4, 1.0f, speed)) return std::unexpected("animator_add_state expects a finite speed");
    const bool loop = lua_isboolean(L, 5) ? (lua_toboolean(L, 5) != 0) : true;
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_animator_add_state(static_cast<uint32_t>(id), std::string_view(state, state_len),
                                               std::string_view(clip, clip_len), speed, loop);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_animator_play(lua_State* L) noexcept {
    int ok1 = 0;
    const lua_Integer id = lua_tointegerx(L, 1, &ok1);
    if (!ok1 || id <= 0) return std::unexpected("animator_play expects a valid animator id");
    size_t state_len = 0;
    const char* state = lua_tolstring(L, 2, &state_len);
    if (!state || state_len == 0) return std::unexpected("animator_play expects a state name string");
    float blend = 0.0f;
    if (!read_opt_f32(L, 3, 0.0f, blend)) return std::unexpected("animator_play expects a finite blend duration");
    bool ok = false;
    if (auto* bridge = get_vm(L)->engine_bridge()) {
        ok = bridge->bridge_animator_play(static_cast<uint32_t>(id), std::string_view(state, state_len), blend);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

BindResult impl_log(lua_State* L) noexcept {
    size_t len = 0;
    const char* msg = lua_tolstring(L, 1, &len);
    if (!msg) return std::unexpected("log expects a string");
    log_message(LogLevel::Info, "Luau", std::string_view(msg, len));
    return 0;
}

// Installs the embedded coroutine scheduler prelude (moonlite.task / wait / cancel_task) before the
// sandbox freezes globals, and remembers its step function in the registry.
void install_scheduler_prelude(lua_State* L) noexcept {
    const EmbeddedLuauModule mod = scheduler_prelude();
    lua_State* thread = lua_newthread(L);
    const int load_rc = luau_load(thread, "@moonlite_scheduler",
                                   reinterpret_cast<const char*>(mod.bytecode.data()),
                                   mod.bytecode.size(), 0);
    if (load_rc != 0) {
        if (const char* err = lua_tostring(thread, -1)) log_message(LogLevel::Error, "Luau", err);
        lua_pop(L, 1);
        return;
    }
    if (lua_resume(thread, L, 0) != LUA_OK) {
        if (const char* err = lua_tostring(thread, -1)) log_message(LogLevel::Error, "Luau", err);
    }
    lua_pop(L, 1); // pop prelude thread

    lua_getglobal(L, "moonlite");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "__scheduler_step");
        if (lua_isfunction(L, -1)) {
            lua_setfield(L, LUA_REGISTRYINDEX, "_MOONLITE_SCHEDULER");
        } else {
            lua_pop(L, 1);
            log_message(LogLevel::Warn, "Luau", "scheduler prelude did not expose __scheduler_step");
        }
    }
    lua_pop(L, 1);
}

struct ApiRegEntry {
    const char* name;
    lua_CFunction func;
    const char* d_luau_sig;
};

constexpr ApiRegEntry kMoonliteApiRegistry[] = {
    {"spawn", luau_trampoline<impl_spawn>, "spawn: () -> Entity"},
    {"destroy", luau_trampoline<impl_destroy>, "destroy: (entity: Entity) -> ()"},
    {"is_alive", luau_trampoline<impl_is_alive>, "is_alive: (entity: Entity) -> boolean"},
    {"entity_bits", luau_trampoline<impl_entity_bits>, "entity_bits: (entity: Entity) -> number"},
    {"add_transform", luau_trampoline<impl_add_transform>, "add_transform: (entity: Entity, pos: vector, qx: number?, qy: number?, qz: number?, qw: number?) -> ()"},
    {"add_velocity", luau_trampoline<impl_add_velocity>, "add_velocity: (entity: Entity, vel: vector) -> ()"},
    {"add_mesh_renderer", luau_trampoline<impl_add_mesh_renderer>, "add_mesh_renderer: (entity: Entity, meshId: number, materialId: number) -> ()"},
    {"get_position", luau_trampoline<impl_get_position>, "get_position: (entity: Entity) -> vector?"},
    {"set_position", luau_trampoline<impl_set_position>, "set_position: (entity: Entity, pos: vector) -> ()"},
    {"commit_transforms", luau_trampoline<impl_commit_transforms>, "commit_transforms: (buf: buffer, count: number) -> ()"},
    {"read_transforms", luau_trampoline<impl_read_transforms>, "read_transforms: (buf: buffer, maxCount: number) -> number"},
    {"alive_count", luau_trampoline<impl_alive_count>, "alive_count: () -> number"},
    {"has_capability", luau_trampoline<impl_has_capability>, "has_capability: (name: string) -> boolean"},
    {"raycast_batch", luau_trampoline<impl_raycast_batch>, "raycast_batch: (reqBuf: buffer, hitBuf: buffer, count: number?) -> number"},
    {"overlap_sphere", luau_trampoline<impl_overlap_sphere>, "overlap_sphere: (x: number, y: number, z: number, radius: number) -> {number}"},
    {"create_mesh", luau_trampoline<impl_create_mesh>, "create_mesh: (vfsPath: string) -> ResourceHandle?"},
    {"create_audio_emitter", luau_trampoline<impl_create_audio_emitter>, "create_audio_emitter: (x: number, y: number, z: number, freqHz: number?) -> ResourceHandle?"},
    {"set_camera", luau_trampoline<impl_set_camera>, "set_camera: (px: number, py: number, pz: number, tx: number, ty: number, tz: number) -> ()"},
    {"set_listener", luau_trampoline<impl_set_listener>, "set_listener: (px: number, py: number, pz: number, fx: number, fy: number, fz: number) -> ()"},
    {"read_input", luau_trampoline<impl_read_input>, "read_input: (buf: buffer) -> boolean"},
    {"draw_ui_rect", luau_trampoline<impl_draw_ui_rect>, "draw_ui_rect: (x: number, y: number, w: number, h: number, r: number?, g: number?, b: number?, a: number?) -> ()"},
    {"draw_text", luau_trampoline<impl_draw_text>, "draw_text: (x: number, y: number, scale: number, text: string, r: number?, g: number?, b: number?, a: number?) -> ()"},
    {"play_animation", luau_trampoline<impl_play_animation>, "play_animation: (entity: Entity, clip: string, timeSec: number?) -> ()"},
    {"add_rigidbody", luau_trampoline<impl_add_rigidbody>, "add_rigidbody: (entity: Entity, shapeType: number?, motionType: number?, hx: number?, hy: number?, hz: number?, mass: number?, isSensor: boolean?) -> number"},
    {"apply_impulse", luau_trampoline<impl_apply_impulse>, "apply_impulse: (bodyId: number, ix: number, iy: number, iz: number) -> ()"},
    {"set_velocity", luau_trampoline<impl_set_velocity>, "set_velocity: (bodyId: number, vx: number, vy: number, vz: number) -> ()"},
    {"poll_collisions", luau_trampoline<impl_poll_collisions>, "poll_collisions: (outBuf: buffer) -> number"},
    {"add_material", luau_trampoline<impl_add_material>, "add_material: (entity: Entity, r: number, g: number, b: number, roughness: number?, metallic: number?, er: number?, eg: number?, eb: number?, alpha: number?) -> ()"},
    {"set_material", luau_trampoline<impl_set_material>, "set_material: (entity: Entity, r: number, g: number, b: number, roughness: number?, metallic: number?, er: number?, eg: number?, eb: number?, alpha: number?) -> ()"},
    {"set_scale", luau_trampoline<impl_set_scale>, "set_scale: (entity: Entity, sx: number, sy: number, sz: number) -> ()"},
    {"set_rotation", luau_trampoline<impl_set_rotation>, "set_rotation: (entity: Entity, qx: number, qy: number, qz: number, qw: number) -> ()"},
    {"add_light", luau_trampoline<impl_add_light>, "add_light: (entity: Entity, r: number, g: number, b: number, intensity: number?, radius: number?) -> ()"},
    {"remove_light", luau_trampoline<impl_remove_light>, "remove_light: (entity: Entity) -> ()"},
    {"emit_particles", luau_trampoline<impl_emit_particles>, "emit_particles: (x: number, y: number, z: number, count: number, r: number, g: number, b: number, speedMin: number, speedMax: number, size: number?, life: number?) -> ()"},
    {"particle_shockwave", luau_trampoline<impl_particle_shockwave>, "particle_shockwave: (x: number, y: number, z: number, radius: number, strength: number) -> ()"},
    {"particle_count", luau_trampoline<impl_particle_count>, "particle_count: () -> number"},
    {"submit_light", luau_trampoline<impl_submit_light>, "submit_light: (x: number, y: number, z: number, radius: number, r: number, g: number, b: number, intensity: number) -> ()"},
    {"set_dir_light", luau_trampoline<impl_set_dir_light>, "set_dir_light: (dx: number, dy: number, dz: number, r: number, g: number, b: number, intensity: number) -> ()"},
    {"set_post_fx", luau_trampoline<impl_set_post_fx>, "set_post_fx: (exposure: number, bloom: number, ssr: number, ibl: number) -> ()"},
    {"set_shockwave_fx", luau_trampoline<impl_set_shockwave_fx>, "set_shockwave_fx: (uvX: number, uvY: number, radius: number, strength: number) -> ()"},
    {"set_chromatic", luau_trampoline<impl_set_chromatic>, "set_chromatic: (amount: number) -> ()"},
    {"set_clear_color", luau_trampoline<impl_set_clear_color>, "set_clear_color: (r: number, g: number, b: number, a: number?) -> ()"},
    {"set_debug_view", luau_trampoline<impl_set_debug_view>, "set_debug_view: (mode: number) -> ()"},
    {"set_time_scale", luau_trampoline<impl_set_time_scale>, "set_time_scale: (scale: number) -> ()"},
    {"time", luau_trampoline<impl_time>, "time: () -> number"},
    {"play_sound", luau_trampoline<impl_play_sound>, "play_sound: (vfsPath: string, x: number, y: number, z: number, gain: number?) -> number"},
    {"play_tone", luau_trampoline<impl_play_tone>, "play_tone: (x: number, y: number, z: number, freqHz: number, durationSec: number?, gain: number?) -> number"},
    {"set_bus_volume", luau_trampoline<impl_set_bus_volume>, "set_bus_volume: (bus: number, volume: number) -> ()"},
    {"load_scene", luau_trampoline<impl_load_scene>, "load_scene: (vfsPath: string) -> boolean"},
    {"switch_scene", luau_trampoline<impl_switch_scene>, "switch_scene: (vfsPath: string) -> boolean"},
    {"unload_scene", luau_trampoline<impl_unload_scene>, "unload_scene: (name: string) -> boolean"},
    {"instantiate_prefab", luau_trampoline<impl_instantiate_prefab>, "instantiate_prefab: (vfsPath: string, x: number, y: number, z: number) -> number"},
    {"input", luau_trampoline<impl_input>, "input: () -> (state: InputState, available: boolean)"},
    {"action", luau_trampoline<impl_action>, "action: (name: string) -> (axis: number, down: boolean, pressed: boolean)"},
    {"viewport", luau_trampoline<impl_viewport>, "viewport: () -> (width: number, height: number)"},
    {"set_mouse_capture", luau_trampoline<impl_set_mouse_capture>, "set_mouse_capture: (enabled: boolean) -> ()"},
    {"dev_flag", luau_trampoline<impl_dev_flag>, "dev_flag: (name: string) -> string?"},
    {"set_locale", luau_trampoline<impl_set_locale>, "set_locale: (locale: string) -> boolean"},
    {"get_locale", luau_trampoline<impl_get_locale>, "get_locale: () -> string"},
    {"register_locale", luau_trampoline<impl_register_locale>, "register_locale: (code: string, name: string) -> ()"},
    {"locales", luau_trampoline<impl_locales>, "locales: () -> { { code: string, name: string } }"},
    {"load_catalog", luau_trampoline<impl_load_catalog>, "load_catalog: (locale: string, catalog: {[string]: string}) -> number"},
    {"tr", luau_trampoline<impl_translate>, "tr: (key: string) -> string"},
    {"measure_text", luau_trampoline<impl_measure_text>, "measure_text: (text: string, scale: number?) -> number"},
    {"navmesh_build", luau_trampoline<impl_navmesh_build>, "navmesh_build: (width: number, depth: number, cellSize: number, blocked: string, originX: number?, originZ: number?) -> boolean"},
    {"navmesh_clear", luau_trampoline<impl_navmesh_clear>, "navmesh_clear: () -> ()"},
    {"navmesh_has", luau_trampoline<impl_navmesh_has>, "navmesh_has: () -> boolean"},
    {"navmesh_walkable", luau_trampoline<impl_navmesh_walkable>, "navmesh_walkable: (x: number, z: number) -> boolean"},
    {"navmesh_path", luau_trampoline<impl_navmesh_path>, "navmesh_path: (sx: number, sy: number, sz: number, tx: number, ty: number, tz: number) -> any"},
    {"net_host", luau_trampoline<impl_net_host>, "net_host: (port: number) -> number"},
    {"net_host_ws", luau_trampoline<impl_net_host_ws>, "net_host_ws: (port: number) -> number"},
    {"net_join", luau_trampoline<impl_net_join>, "net_join: (address: string) -> boolean"},
    {"net_disconnect", luau_trampoline<impl_net_disconnect>, "net_disconnect: () -> ()"},
    {"net_send_input", luau_trampoline<impl_net_send_input>, "net_send_input: (moveX: number, moveZ: number) -> boolean"},
    {"net_connected", luau_trampoline<impl_net_connected>, "net_connected: () -> boolean"},
    {"net_local_id", luau_trampoline<impl_net_local_id>, "net_local_id: () -> number"},
    {"net_players", luau_trampoline<impl_net_players>, "net_players: () -> any"},
    {"material", luau_trampoline<impl_material>, "material: (name: string) -> number"},
    {"animator_create", luau_trampoline<impl_animator_create>, "animator_create: () -> number"},
    {"animator_add_state", luau_trampoline<impl_animator_add_state>, "animator_add_state: (animatorId: number, state: string, clipVfsPath: string, speed: number?, loop: boolean?) -> boolean"},
    {"animator_play", luau_trampoline<impl_animator_play>, "animator_play: (animatorId: number, state: string, blendSec: number?) -> boolean"},
    {"log", luau_trampoline<impl_log>, "log: (message: string) -> ()"},
};

void install_stdlib_guards(lua_State* L) noexcept {
    lua_getglobal(L, "string");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "rep");
        if (lua_isfunction(L, -1)) {
            lua_pushcclosure(L, safe_string_rep, "rep", 1);
            lua_setfield(L, -2, "rep");
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getglobal(L, "table");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "sort");
        if (lua_isfunction(L, -1)) {
            lua_pushcclosure(L, safe_table_sort, "sort", 1);
            lua_setfield(L, -2, "sort");
        } else {
            lua_pop(L, 1);
        }
        lua_getfield(L, -1, "concat");
        if (lua_isfunction(L, -1)) {
            lua_pushcclosure(L, safe_table_concat, "concat", 1);
            lua_setfield(L, -2, "concat");
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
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

void on_luau_debugstep(lua_State* L, lua_Debug* /*ar*/) noexcept {
    if (!L) return;
    LuauVm* vm = get_vm(L);
    if (!vm) return;
    if (vm->debug_root_thread_ && L != vm->debug_root_thread_) return;

    lua_Debug info{};
    if (!lua_getinfo(L, 0, "sl", &info)) return;
    const std::string chunk = normalize_chunk_source(info.source);
    const uint32_t line = info.currentline > 0 ? static_cast<uint32_t>(info.currentline) : 0u;
    const int depth = lua_stackdepth(L);

    if (vm->profiling_enabled_) {
        vm->update_debug_profile(chunk, depth);
    }
    if (!vm->debugger_enabled_ || chunk.empty() || line == 0) return;

    if (vm->resume_skip_active_) {
        if (chunk == vm->resume_skip_chunk_ && line == vm->resume_skip_line_ &&
            depth == vm->resume_skip_depth_) {
            return; // still executing the instruction where we just paused
        }
        vm->resume_skip_active_ = false;
    }

    if (vm->debug_step_mode_ != LuauVm::DebugStepMode::Continue) {
        bool stop = false;
        switch (vm->debug_step_mode_) {
            case LuauVm::DebugStepMode::StepIn:
                stop = (chunk != vm->debug_step_chunk_ || line != vm->debug_step_line_ ||
                        depth != vm->debug_step_depth_);
                break;
            case LuauVm::DebugStepMode::StepOver:
                stop = depth < vm->debug_step_depth_ ||
                       (depth == vm->debug_step_depth_ &&
                        (chunk != vm->debug_step_chunk_ || line != vm->debug_step_line_));
                break;
            case LuauVm::DebugStepMode::StepOut:
                stop = depth < vm->debug_step_depth_;
                break;
            default:
                break;
        }
        if (stop) {
            vm->capture_debug_pause(L, depth, chunk, line, DebugPauseReason::Step, 0);
            return;
        }
    }

    if (vm->debug_pause_requested_) {
        vm->debug_pause_requested_ = false;
        vm->capture_debug_pause(L, depth, chunk, line, DebugPauseReason::Pause, 0);
        return;
    }

    for (const auto& bp : vm->breakpoints_) {
        if (bp.enabled && bp.line == line && bp.chunk == chunk) {
            vm->capture_debug_pause(L, depth, chunk, line, DebugPauseReason::Breakpoint, bp.id);
            return;
        }
    }
}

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
    cb->debugstep = &on_luau_debugstep;
    cb->debugbreak = &on_luau_debugstep;

    luaL_openlibs(L_);
    install_stdlib_guards(L_);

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

    // Register `moonlite` API table from unified registry
    constexpr size_t kApiCount = sizeof(kMoonliteApiRegistry) / sizeof(kMoonliteApiRegistry[0]);
    luaL_Reg regs[kApiCount + 1]{};
    for (size_t i = 0; i < kApiCount; ++i) {
        regs[i] = {kMoonliteApiRegistry[i].name, kMoonliteApiRegistry[i].func};
    }
    regs[kApiCount] = {nullptr, nullptr};
    luaL_register(L_, "moonlite", regs);
    lua_pop(L_, 1);

    // Coroutine scheduler prelude must run before luaL_sandbox freezes the moonlite table
    install_scheduler_prelude(L_);

    // Freeze globals and enable safeenv
    luaL_sandbox(L_);

    // Inject granted Capability Objects (read-only sub-tables inside `moonlite`)
    refresh_capability_objects();

    // Keep `persistent` writable across hot reloads while globals/libs remain frozen
    lua_getfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_PERSISTENT");
    if (lua_istable(L_, -1)) {
        lua_setreadonly(L_, -1, 0);
    }
    lua_pop(L_, 1);

    return {};
}

Result<std::vector<std::byte>> LuauVm::compile_source(std::string_view source, int opt_level) noexcept {
#if MOONLITE_ENABLE_LUAU_COMPILER
    lua_CompileOptions opts{};
    opts.optimizationLevel = opt_level;
    opts.debugLevel = 2; // full local/upvalue names for DAP debugger inspection
    opts.typeInfoLevel = 1;
    size_t out_sz = 0;
    char* bc = luau_compile(source.data(), source.size(), &opts, &out_sz);
    if (!bc) {
        return make_error(ErrorCode::ScriptCompileError, "luau_compile returned null");
    }
    std::vector<std::byte> res(out_sz);
    std::memcpy(res.data(), bc, out_sz);
    std::free(bc);

    // Luau signals compile errors by encoding leading byte 0 in bytecode.
    if (!res.empty() && static_cast<uint8_t>(res[0]) == 0) {
        const std::string message(
            reinterpret_cast<const char*>(res.data() + 1), res.size() - 1);
        log_message(LogLevel::Error, "Luau", message);
        return make_error(ErrorCode::ScriptCompileError,
                          message.empty() ? "luau syntax/compile error" : message);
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
    const bool hook_active = needs_vm_hook();
    if (hook_active) {
        lua_singlestep(thread, 1);
        debug_root_thread_ = thread;
        profile_last_tick_ = std::chrono::steady_clock::now();
    }

    const int rc = lua_resume(thread, L_, nargs);

    debug_root_thread_ = nullptr;
    if (hook_active) lua_singlestep(thread, 0);
    end_budget();

    if (rc == LUA_BREAK || debug_paused_) {
        // Debug breakpoint/step: keep the suspended coroutine alive in the registry so a
        // subsequent DAP continue/step can resume exactly where execution stopped.
        world_.commands().commit_segment(token);
        debug_memcat_ = memcat;
        debug_deadline_ms_ = deadline_ms;
        store_paused_thread(thread);
        return {};
    }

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

    std::span<const std::byte> exec_span = bytecode;
    if (config_.require_signed_bytecode) {
        auto verified = verify_signed_bytecode(config_.bytecode_hmac_key, bytecode);
        if (!verified) {
            return std::unexpected(verified.error());
        }
        exec_span = *verified;
    }

    lua_State* thread = lua_newthread(L_);
    lua_setmemcat(thread, memcat);
    luaL_sandboxthread(thread);

    const std::string cname(chunk_name);
    const int load_rc = luau_load(
        thread,
        cname.c_str(),
        reinterpret_cast<const char*>(exec_span.data()),
        exec_span.size(),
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
    if (config_.require_signed_bytecode) {
        auto signed_bc = sign_bytecode(config_.bytecode_hmac_key, *bc);
        return exec_bytecode(signed_bc, chunk_name, memcat, deadline_ms);
    }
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

VoidResult LuauVm::step_scheduler(double dt, uint8_t memcat, double deadline_ms) noexcept {
    if (!L_) return make_error(ErrorCode::InternalError, "LuauVm not initialized");

    lua_State* thread = lua_newthread(L_);
    lua_setmemcat(thread, memcat);
    luaL_sandboxthread(thread);

    // Fetch the step function *after* pushing the thread, so lua_xmove moves the function
    // (not the thread itself) onto the thread stack.
    lua_getfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_SCHEDULER");
    if (!lua_isfunction(L_, -1)) {
        lua_pop(L_, 2); // function + thread
        return {};
    }

    lua_xmove(L_, thread, 1); // move the scheduler step function onto the thread
    lua_pushnumber(thread, dt);
    auto res = run_protected_thread(thread, 1, memcat, deadline_ms);
    lua_pop(L_, 1); // pop thread from L_
    return res;
}

VoidResult LuauVm::call_entity_script(std::string_view module_name, std::string_view fn_name,
                                      EntityId entity, double dt,
                                      uint8_t memcat, double deadline_ms) noexcept {
    if (!L_) return make_error(ErrorCode::InternalError, "LuauVm not initialized");

    lua_State* thread = lua_newthread(L_);
    lua_setmemcat(thread, memcat);
    luaL_sandboxthread(thread);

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
        return make_error(ErrorCode::ScriptRuntimeError, "failed to require script module");
    }
    if (!lua_istable(thread, -1)) {
        lua_pop(L_, 1);
        return make_error(ErrorCode::ScriptRuntimeError, "script module did not return table");
    }

    const std::string fn(fn_name);
    lua_getfield(thread, -1, fn.c_str());
    if (!lua_isfunction(thread, -1)) {
        lua_pop(L_, 1);
        return make_error(ErrorCode::NotFound, "script function not found");
    }

    lua_pushlightuserdatatagged(thread, reinterpret_cast<void*>(entity.to_bits()), kTagEntity);
    lua_pushnumber(thread, dt);
    auto res = run_protected_thread(thread, 2, memcat, deadline_ms);
    lua_pop(L_, 1);
    return res;
}

// ---------------- M4 Luau debug hook + DAP state ----------------

void LuauVm::set_debugger_enabled(bool enabled) noexcept {
    debugger_enabled_ = enabled;
    if (!enabled) {
        debug_pause_requested_ = false;
        debug_step_mode_ = DebugStepMode::Continue;
    }
}

uint32_t LuauVm::add_breakpoint(std::string_view chunk, uint32_t line) noexcept {
    if (chunk.empty() || line == 0 || breakpoints_.size() >= 1024) return 0;
    for (const auto& bp : breakpoints_) {
        if (bp.chunk == chunk && bp.line == line) return bp.id;
    }
    const uint32_t id = next_breakpoint_id_++;
    breakpoints_.push_back(DebugBreakpoint{id, std::string(chunk), line, true});
    return id;
}

std::vector<uint32_t> LuauVm::set_breakpoints(std::string_view chunk,
                                              std::span<const uint32_t> lines) noexcept {
    std::vector<uint32_t> ids;
    // Replace all breakpoints previously configured for this source.
    breakpoints_.erase(std::remove_if(breakpoints_.begin(), breakpoints_.end(),
                                      [&](const DebugBreakpoint& bp) { return bp.chunk == chunk; }),
                       breakpoints_.end());
    ids.reserve(lines.size());
    for (uint32_t line : lines) {
        const uint32_t id = add_breakpoint(chunk, line);
        if (id != 0) ids.push_back(id);
    }
    return ids;
}

void LuauVm::remove_breakpoint(uint32_t id) noexcept {
    breakpoints_.erase(std::remove_if(breakpoints_.begin(), breakpoints_.end(),
                                      [&](const DebugBreakpoint& bp) { return bp.id == id; }),
                       breakpoints_.end());
}

void LuauVm::store_paused_thread(lua_State* thread) noexcept {
    paused_thread_ = thread;
    if (!L_ || lua_gettop(L_) <= 0) return;
    // Caller has the thread value at the top of the main stack; copy it into the registry
    // so popping the stack slot does not let GC collect the suspended coroutine.
    lua_pushvalue(L_, -1);
    lua_setfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_DEBUG_THREAD");
}

void LuauVm::capture_debug_pause(lua_State* thread, int depth, const std::string& chunk,
                                 uint32_t line, DebugPauseReason reason, uint32_t bp_id) noexcept {
    debug_state_ = DebugPauseState{};
    debug_state_.paused = true;
    debug_state_.reason = reason;
    debug_state_.breakpoint_id = bp_id;
    debug_state_.chunk = chunk;
    debug_state_.line = line;
    debug_state_.stack_depth = depth;

    // Stack trace via lua_getinfo on the paused thread (no 'f' request => no stack mutation).
    for (int level = 0; level < 24; ++level) {
        lua_Debug ar{};
        if (!lua_getinfo(thread, level, "sln", &ar)) break;
        DebugStackFrame frame{};
        frame.chunk = normalize_chunk_source(ar.source);
        frame.line = ar.currentline > 0 ? static_cast<uint32_t>(ar.currentline) : 0u;
        if (ar.name) frame.function = ar.name;
        else if (ar.what) frame.function = ar.what;
        else frame.function.push_back('?');
        debug_state_.stack.push_back(std::move(frame));
    }

    // Locals of the innermost frame.
    const int saved_top = lua_gettop(thread);
    for (int n = 1; n <= 32; ++n) {
        const char* raw = lua_getlocal(thread, 0, n);
        if (!raw) break;
        std::string name(raw);
        if (!name.empty() && name[0] != '(') {
            std::string value;
            const int t = lua_type(thread, -1);
            if (t == LUA_TNIL) value = "nil";
            else if (t == LUA_TBOOLEAN) value = lua_toboolean(thread, -1) ? "true" : "false";
            else if (t == LUA_TNUMBER) {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(lua_tonumber(thread, -1)));
                value = buf;
            } else if (t == LUA_TSTRING) {
                size_t len = 0;
                const char* s = lua_tolstring(thread, -1, &len);
                if (s) value.assign(s, std::min<size_t>(len, 96));
            } else if (t == LUA_TTABLE) value = "table";
            else if (t == LUA_TFUNCTION) value = "function";
            else value = lua_typename(thread, t) ? lua_typename(thread, t) : "value";
            debug_state_.locals.push_back(DebugVariable{std::move(name), std::move(value)});
        }
        lua_pop(thread, 1);
    }
    while (lua_gettop(thread) > saved_top) lua_pop(thread, 1);

    debug_paused_ = true;
    debug_pause_requested_ = false;
    debug_step_mode_ = DebugStepMode::Continue;
    resume_skip_active_ = true;
    resume_skip_chunk_ = chunk;
    resume_skip_line_ = line;
    resume_skip_depth_ = depth;
    lua_break(thread);
    if (debug_callback_) debug_callback_(debug_state_);
}

VoidResult LuauVm::resume_debug_run(double deadline_ms) noexcept {
    if (!L_ || !paused_thread_) {
        return make_error(ErrorCode::InvalidArgument, "debugger is not paused");
    }
    lua_getfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_DEBUG_THREAD");
    lua_State* th = lua_tothread(L_, -1);
    if (!th) {
        lua_pop(L_, 1);
        paused_thread_ = nullptr;
        debug_paused_ = false;
        return make_error(ErrorCode::InternalError, "paused script thread missing");
    }
    const uint8_t memcat = debug_memcat_;
    const double dl = deadline_ms > 0.0 ? deadline_ms : debug_deadline_ms_;
    auto res = run_protected_thread(th, 0, memcat, dl);
    if (!debug_paused_) {
        lua_pushnil(L_);
        lua_setfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_DEBUG_THREAD");
        paused_thread_ = nullptr;
    }
    lua_pop(L_, 1);
    return res;
}

VoidResult LuauVm::debug_continue(double deadline_ms) noexcept {
    if (!debug_paused_) {
        return make_error(ErrorCode::InvalidArgument, "debugger is not paused");
    }
    debug_paused_ = false;
    debug_state_.paused = false;
    debug_step_mode_ = DebugStepMode::Continue;
    return resume_debug_run(deadline_ms);
}

VoidResult LuauVm::request_debug_step(DebugStepMode mode, double deadline_ms) noexcept {
    if (!debug_paused_) {
        return make_error(ErrorCode::InvalidArgument, "debugger is not paused");
    }
    debug_step_mode_ = mode;
    debug_step_depth_ = debug_state_.stack_depth;
    debug_step_chunk_ = debug_state_.chunk;
    debug_step_line_ = debug_state_.line;
    debug_paused_ = false;
    debug_state_.paused = false;
    return resume_debug_run(deadline_ms);
}

VoidResult LuauVm::debug_step_in(double deadline_ms) noexcept {
    return request_debug_step(DebugStepMode::StepIn, deadline_ms);
}

VoidResult LuauVm::debug_step_over(double deadline_ms) noexcept {
    return request_debug_step(DebugStepMode::StepOver, deadline_ms);
}

VoidResult LuauVm::debug_step_out(double deadline_ms) noexcept {
    return request_debug_step(DebugStepMode::StepOut, deadline_ms);
}

void LuauVm::debug_abort() noexcept {
    if (L_) {
        lua_pushnil(L_);
        lua_setfield(L_, LUA_REGISTRYINDEX, "_MOONLITE_DEBUG_THREAD");
    }
    paused_thread_ = nullptr;
    debug_paused_ = false;
    debug_state_.paused = false;
    debug_step_mode_ = DebugStepMode::Continue;
    resume_skip_active_ = false;
    debug_pause_requested_ = false;
}

// ---------------- M4 per-script flame graph profiler ----------------

void LuauVm::set_profiling_enabled(bool enabled) noexcept {
    profiling_enabled_ = enabled;
    if (!enabled) {
        profile_stack_.clear();
    }
}

void LuauVm::reset_script_profile() noexcept {
    profile_nodes_.clear();
    profile_stack_.clear();
    profile_roots_.clear();
    profile_base_depth_ = -1;
    profile_last_depth_ = 0;
    profile_last_tick_ = std::chrono::steady_clock::now();
}

void LuauVm::update_debug_profile(const std::string& chunk, int depth) noexcept {
    const auto now = std::chrono::steady_clock::now();
    double delta = std::chrono::duration<double, std::milli>(now - profile_last_tick_).count();
    profile_last_tick_ = now;
    if (!std::isfinite(delta) || delta < 0.0 || delta > 250.0) delta = 0.0;
    if (chunk.empty()) return;

    if (profile_base_depth_ < 0) {
        profile_base_depth_ = depth;
        profile_last_depth_ = depth;
    }
    auto attach = [&](bool as_root, uint32_t parent, const std::string& name) noexcept -> uint32_t {
        if (!as_root) {
            for (uint32_t c : profile_nodes_[parent].children) {
                if (profile_nodes_[c].name == name) {
                    ++profile_nodes_[c].calls;
                    return c;
                }
            }
        }
        if (profile_nodes_.size() >= 4096) {
            if (!as_root && !profile_nodes_[parent].children.empty()) {
                return profile_nodes_[parent].children.front();
            }
            return parent;
        }
        const uint32_t idx = static_cast<uint32_t>(profile_nodes_.size());
        profile_nodes_.push_back(DebugProfileNode{name, 0.0, 1u, {}});
        if (as_root) profile_roots_.push_back(idx);
        else profile_nodes_[parent].children.push_back(idx);
        return idx;
    };

    auto replace_top = [&](const std::string& name) noexcept {
        if (profile_stack_.size() <= 1) {
            if (!profile_stack_.empty()) profile_stack_.pop_back();
            const uint32_t idx = attach(true, 0, name);
            profile_stack_.push_back(idx);
        } else {
            profile_stack_.pop_back();
            const uint32_t parent = profile_stack_.back();
            const uint32_t idx = attach(false, parent, name);
            profile_stack_.push_back(idx);
        }
    };

    if (profile_stack_.empty()) {
        profile_stack_.push_back(attach(true, 0, chunk));
    } else if (depth > profile_last_depth_) {
        const uint32_t parent = profile_stack_.back();
        profile_stack_.push_back(attach(false, parent, chunk));
    } else if (depth < profile_last_depth_) {
        const int32_t desired = std::max<int32_t>(1, depth - profile_base_depth_ + 1);
        while (static_cast<int32_t>(profile_stack_.size()) > desired && !profile_stack_.empty()) {
            profile_stack_.pop_back();
        }
        if (profile_stack_.empty()) profile_stack_.push_back(attach(true, 0, chunk));
        else if (profile_nodes_[profile_stack_.back()].name != chunk) replace_top(chunk);
    } else if (!profile_nodes_.empty() &&
               profile_nodes_[profile_stack_.back()].name != chunk) {
        replace_top(chunk);
    }

    if (!profile_stack_.empty()) {
        profile_nodes_[profile_stack_.back()].self_ms += delta;
        ++profile_nodes_[profile_stack_.back()].calls;
    }
    profile_last_depth_ = depth;
}

ScriptProfileSnapshot LuauVm::script_profile_snapshot() const noexcept {
    ScriptProfileSnapshot snap;
    if (profile_nodes_.empty()) return snap;

    auto aggregate_script = [&](const DebugProfileNode& n, double total_ms) {
        for (size_t i = 0; i < snap.scripts.size(); ++i) {
            if (snap.scripts[i].module == n.name) {
                snap.scripts[i].self_ms += n.self_ms;
                snap.scripts[i].total_ms += total_ms;
                snap.scripts[i].calls += n.calls;
                return;
            }
        }
        snap.scripts.push_back(core::ScriptTimeStat{n.name, n.self_ms, total_ms, n.calls});
    };

    auto build = [&](auto&& self, uint32_t idx) noexcept -> core::FlameNode {
        const DebugProfileNode& src = profile_nodes_[idx];
        core::FlameNode out;
        out.name = src.name;
        out.self_ms = src.self_ms;
        out.calls = src.calls;
        for (uint32_t child_idx : src.children) {
            if (child_idx >= profile_nodes_.size()) continue;
            out.children.push_back(self(self, child_idx));
            out.total_ms += out.children.back().total_ms;
        }
        out.total_ms += out.self_ms;
        aggregate_script(src, out.total_ms);
        return out;
    };

    for (uint32_t root_idx : profile_roots_) {
        if (root_idx >= profile_nodes_.size()) continue;
        core::FlameNode root = build(build, root_idx);
        snap.total_ms += root.total_ms;
        snap.roots.push_back(std::move(root));
    }
    return snap;
}

std::vector<core::FlameNode> LuauVm::script_flame_graph() const noexcept {
    return script_profile_snapshot().roots;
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
    refresh_capability_objects();
}

bool LuauVm::has_capability(std::string_view name) const noexcept {
    auto it = capabilities_.find(std::string(name));
    return it != capabilities_.end() && it->second;
}

void LuauVm::refresh_capability_objects() noexcept {
    if (!L_) return;
    lua_getglobal(L_, "moonlite");
    if (!lua_istable(L_, -1)) {
        lua_pop(L_, 1);
        return;
    }
    lua_setreadonly(L_, -1, 0);

    // cloud_save capability object
    if (has_capability("cloud_save")) {
        lua_createtable(L_, 0, 2);
        lua_pushcfunction(L_, luau_trampoline<impl_cap_cloud_read>, "read");
        lua_setfield(L_, -2, "read");
        lua_pushcfunction(L_, luau_trampoline<impl_cap_cloud_write>, "write");
        lua_setfield(L_, -2, "write");
        lua_setreadonly(L_, -1, 1);
    } else {
        lua_pushnil(L_);
    }
    lua_setfield(L_, -2, "cloud_save");

    // leaderboard capability object
    if (has_capability("leaderboard")) {
        lua_createtable(L_, 0, 1);
        lua_pushcfunction(L_, luau_trampoline<impl_cap_leaderboard_submit>, "submit");
        lua_setfield(L_, -2, "submit");
        lua_setreadonly(L_, -1, 1);
    } else {
        lua_pushnil(L_);
    }
    lua_setfield(L_, -2, "leaderboard");

    // iap capability object
    if (has_capability("iap")) {
        lua_createtable(L_, 0, 1);
        lua_pushcfunction(L_, luau_trampoline<impl_cap_iap_purchase>, "purchase");
        lua_setfield(L_, -2, "purchase");
        lua_setreadonly(L_, -1, 1);
    } else {
        lua_pushnil(L_);
    }
    lua_setfield(L_, -2, "iap");

    // multiplayer capability object
    if (has_capability("multiplayer")) {
        lua_createtable(L_, 0, 1);
        lua_pushcfunction(L_, luau_trampoline<impl_cap_net_send>, "send");
        lua_setfield(L_, -2, "send");
        lua_setreadonly(L_, -1, 1);
    } else {
        lua_pushnil(L_);
    }
    lua_setfield(L_, -2, "multiplayer");

    lua_setreadonly(L_, -1, 1);
    lua_pop(L_, 1);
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

namespace {
struct SignedBytecodeHeader {
    char magic[4]{'M', 'L', 'S', 'G'};
    uint32_t version{1};
    Hash256 mac{};
};
static_assert(sizeof(SignedBytecodeHeader) == 40);
} // namespace

std::vector<std::byte> LuauVm::sign_bytecode(const Hash256& key, std::span<const std::byte> bytecode) noexcept {
    SignedBytecodeHeader hdr;
    hdr.mac = blake3_keyed_256(key, bytecode);
    std::vector<std::byte> out(sizeof(SignedBytecodeHeader) + bytecode.size());
    std::memcpy(out.data(), &hdr, sizeof(SignedBytecodeHeader));
    if (!bytecode.empty()) {
        std::memcpy(out.data() + sizeof(SignedBytecodeHeader), bytecode.data(), bytecode.size());
    }
    return out;
}

Result<std::span<const std::byte>> LuauVm::verify_signed_bytecode(const Hash256& key,
                                                                  std::span<const std::byte> packet) noexcept {
    if (packet.size() <= sizeof(SignedBytecodeHeader)) {
        return make_error(ErrorCode::ScriptCompileError, "signed bytecode packet too short");
    }
    SignedBytecodeHeader hdr{};
    std::memcpy(&hdr, packet.data(), sizeof(SignedBytecodeHeader));
    if (std::memcmp(hdr.magic, "MLSG", 4) != 0 || hdr.version != 1) {
        return make_error(ErrorCode::ScriptCompileError, "invalid signed bytecode header");
    }
    const auto payload = packet.subspan(sizeof(SignedBytecodeHeader));
    const Hash256 expected = blake3_keyed_256(key, payload);
    uint8_t diff = 0;
    for (size_t i = 0; i < expected.size(); ++i) {
        diff |= static_cast<uint8_t>(hdr.mac[i] ^ expected[i]);
    }
    if (diff != 0) {
        return make_error(ErrorCode::ScriptCompileError, "bytecode MAC verification failed");
    }
    return payload;
}

std::string LuauVm::generate_d_luau() noexcept {
    std::string out = R"(--!strict
-- Auto-generated MoonLite Engine Luau Type Definitions (.d.luau)

export type Entity = any
export type InputState = {
    move_x: number,
    move_y: number,
    look_dx: number,
    look_dy: number,
    mouse_x: number,
    mouse_y: number,
    buttons: number,
    pressed: number,
    viz: number,
}
export type ResourceHandle = {
    destroy: (self: ResourceHandle) -> (),
    is_alive: (self: ResourceHandle) -> boolean,
}

export type CloudSaveCapability = {
    read: (key: string) -> buffer?,
    write: (key: string, data: buffer | string) -> boolean,
}
export type LeaderboardCapability = {
    submit: (board: string, score: number) -> boolean,
}
export type IapCapability = {
    purchase: (sku: string) -> boolean,
}
export type MultiplayerCapability = {
    send: (channel: string, payload: buffer | string) -> boolean,
}

declare moonlite: {
)";
    for (const auto& entry : kMoonliteApiRegistry) {
        out += "    ";
        out += entry.d_luau_sig;
        out += ",\n";
    }
    out += R"(    -- Coroutine scheduler installed by the embedded prelude (never shadows native bindings)
    task: (fn: (...any) -> ...any, ...any) -> any,
    wait: (seconds: number?) -> (),
    cancel_task: (task: any) -> (),
    task_count: () -> number,
    cloud_save: CloudSaveCapability?,
    leaderboard: LeaderboardCapability?,
    iap: IapCapability?,
    multiplayer: MultiplayerCapability?,
}

declare persistent: { [string]: any }
)";
    return out;
}

EmbeddedLuauModule scheduler_prelude() noexcept {
    return EmbeddedLuauModule{
        std::string_view(kSchedulerPreludeSource),
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(kSchedulerPreludeBytecode),
                                   sizeof(kSchedulerPreludeBytecode))};
}

// ---------------- ModVmPool ----------------

Result<LuauVm*> ModVmPool::get_or_create_mod(std::string_view mod_id,
                                              size_t memory_cap_bytes,
                                              IScriptEngineBridge* bridge) noexcept {
    const std::string key(mod_id);
    if (auto it = mods_.find(key); it != mods_.end() && it->second.vm) {
        return it->second.vm.get();
    }
    LuauSandboxConfig cfg = base_config_;
    cfg.global_memory_limit_bytes = memory_cap_bytes;
    cfg.allow_loadstring = false;
    cfg.strict_vfs_require = true;

    auto vm = std::make_unique<LuauVm>(world_, vfs_, cfg);
    if (bridge) {
        vm->set_engine_bridge(bridge);
    }
    if (auto r = vm->initialize(); !r) {
        return std::unexpected(r.error());
    }
    // Untrusted UGC VMs start with strict memcat 2 cap and zero capabilities
    vm->set_memcat_limit(2, memory_cap_bytes);
    LuauVm* ptr = vm.get();
    ModEntry entry{};
    entry.vm = std::move(vm);
    entry.status = ModStatus::Loaded;
    entry.limits.memory_cap_bytes = memory_cap_bytes;
    entry.limits.cpu_deadline_ms = base_config_.default_cpu_deadline_ms;
    mods_[key] = std::move(entry);
    return ptr;
}

LuauVm* ModVmPool::find_mod(std::string_view mod_id) noexcept {
    auto it = mods_.find(std::string(mod_id));
    return (it == mods_.end()) ? nullptr : it->second.vm.get();
}

void ModVmPool::unload_mod(std::string_view mod_id) noexcept {
    const std::string key(mod_id);
    auto it = mods_.find(key);
    if (it != mods_.end()) {
        if (!it->second.signed_path.empty()) vfs_.remove_overlay_file(it->second.signed_path);
        mods_.erase(it);
    }
}

size_t ModVmPool::active_mod_count() const noexcept {
    size_t count = 0;
    for (const auto& kv : mods_) {
        if (kv.second.status == ModStatus::Loaded && kv.second.vm) ++count;
    }
    return count;
}

Result<uint32_t> ModVmPool::load_signed_mod(std::string_view mod_id,
                                             std::span<const std::byte> signed_packet,
                                             const ModLimits& limits,
                                             const Hash256& signing_key) noexcept {
    if (mod_id.empty() || signed_packet.empty()) {
        return make_error(ErrorCode::InvalidArgument, "mod id and signed packet required");
    }
    const std::string key(mod_id);
    unload_mod(key);

    // Verify MLSG (keyed BLAKE3-256) envelope before creating any VM or touching VFS.
    auto verified = LuauVm::verify_signed_bytecode(signing_key, signed_packet);
    if (!verified) {
        ModEntry rejected{};
        rejected.status = ModStatus::SignatureRejected;
        rejected.limits = limits;
        mods_[key] = std::move(rejected);
        return make_error(ErrorCode::ScriptCompileError, "mod signature rejected");
    }

    ModLimits eff = limits;
    if (eff.memory_cap_bytes < 64ULL * 1024ULL) eff.memory_cap_bytes = 64ULL * 1024ULL;
    if (!(eff.cpu_deadline_ms > 0.0)) eff.cpu_deadline_ms = 2.0;

    LuauSandboxConfig cfg = base_config_;
    cfg.global_memory_limit_bytes = eff.memory_cap_bytes;
    cfg.default_cpu_deadline_ms = eff.cpu_deadline_ms;
    cfg.allow_loadstring = false;
    cfg.strict_vfs_require = true;
    cfg.require_signed_bytecode = true;
    cfg.bytecode_hmac_key = signing_key;

    const std::string vfs_path = "scripts/" + key + ".luauc";
    vfs_.put_overlay_file(vfs_path, std::vector<std::byte>(signed_packet.begin(), signed_packet.end()));

    auto vm = std::make_unique<LuauVm>(world_, vfs_, cfg);
    if (auto r = vm->initialize(); !r) {
        vfs_.remove_overlay_file(vfs_path);
        return std::unexpected(r.error());
    }
    vm->set_memcat_limit(2, eff.memory_cap_bytes);

    ModEntry entry{};
    entry.vm = std::move(vm);
    entry.status = ModStatus::Loaded;
    entry.limits = eff;
    entry.signed_path = vfs_path;
    mods_[key] = std::move(entry);

    auto& stored = mods_[key];
    auto init_res = stored.vm->call_module_function(key, "on_init", 0.0, 2, eff.cpu_deadline_ms);
    if (!init_res && init_res.error().code != ErrorCode::NotFound) {
        if (init_res.error().code == ErrorCode::ScriptTimeout) {
            stored.status = ModStatus::FusedCpu;
        } else if (init_res.error().code == ErrorCode::ScriptMemoryLimit) {
            stored.status = ModStatus::FusedMemory;
        } else {
            stored.status = ModStatus::RuntimeError;
        }
        stored.vm.reset();
    }
    return static_cast<uint32_t>(1);
}

ModTickResult ModVmPool::tick_mod(std::string_view mod_id, double dt, double budget_ms) noexcept {
    ModTickResult out{};
    auto it = mods_.find(std::string(mod_id));
    if (it == mods_.end()) {
        out.status = ModStatus::Unloaded;
        return out;
    }
    ModEntry& entry = it->second;
    out.status = entry.status;
    if (entry.status != ModStatus::Loaded || !entry.vm) {
        out.error_code = entry.status == ModStatus::FusedCpu ? ErrorCode::ScriptTimeout
                         : entry.status == ModStatus::FusedMemory ? ErrorCode::ScriptMemoryLimit
                         : ErrorCode::Ok;
        return out;
    }
    const double deadline = budget_ms > 0.0 ? budget_ms : entry.limits.cpu_deadline_ms;
    auto res = entry.vm->call_module_function(mod_id, "on_update", dt, 2, deadline);
    out.memory_live_bytes = entry.vm->alloc_stats().live_bytes;
    if (res) {
        out.executed = true;
        out.status = ModStatus::Loaded;
        return out;
    }
    out.error_code = res.error().code;
    if (res.error().code == ErrorCode::ScriptTimeout) {
        entry.status = ModStatus::FusedCpu;
        entry.vm.reset();
    } else if (res.error().code == ErrorCode::ScriptMemoryLimit) {
        entry.status = ModStatus::FusedMemory;
        entry.vm.reset();
    } else {
        entry.status = ModStatus::RuntimeError;
        entry.vm.reset();
    }
    out.status = entry.status;
    return out;
}

ModStatus ModVmPool::mod_status(std::string_view mod_id) const noexcept {
    auto it = mods_.find(std::string(mod_id));
    return it == mods_.end() ? ModStatus::Unloaded : it->second.status;
}

size_t ModVmPool::tick_all_mods(double dt, double budget_ms) noexcept {
    std::vector<std::string> ids;
    ids.reserve(mods_.size());
    for (const auto& kv : mods_) ids.push_back(kv.first);
    size_t executed = 0;
    for (const auto& id : ids) {
        const ModTickResult r = tick_mod(id, dt, budget_ms);
        if (r.executed) ++executed;
    }
    return executed;
}

bool ModVmPool::fuse_mod(std::string_view mod_id, ModStatus reason) noexcept {
    auto it = mods_.find(std::string(mod_id));
    if (it == mods_.end()) return false;
    it->second.status = reason;
    it->second.vm.reset();
    if (!it->second.signed_path.empty()) {
        vfs_.remove_overlay_file(it->second.signed_path);
    }
    return true;
}

} // namespace moonlite::script
