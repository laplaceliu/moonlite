#pragma once

#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <cstring>
#include <expected>
#include <string_view>

namespace moonlite::script {

// Error string_view MUST point to static/literal storage (never stack/heap that dies before trampoline error).
using BindResult = std::expected<int, std::string_view>;

// Two-phase trampoline for -fno-exceptions + LUA_USE_LONGJMP=1 (ecs_luau_binding.md §1.3).
// Inner Fn MUST NOT call any Lua API that may longjmp (luaL_error, luaL_check*, etc.)
// while C++ RAII objects are alive on the stack.
template <auto Fn>
int luau_trampoline(lua_State* L) noexcept {
    char err[128];
    bool failed = false;
    int n = 0;
    {
        BindResult r = Fn(L);
        if (r) {
            n = *r;
        } else {
            failed = true;
            const size_t len = std::min(r.error().size(), sizeof(err) - 1);
            if (len > 0) {
                std::memcpy(err, r.error().data(), len);
            }
            err[len] = '\0';
        }
    } // All C++ RAII objects inside Fn's scope are destroyed before longjmp!
    if (failed) {
        luaL_error(L, "%s", err); // Does not return (longjmp)
    }
    return n;
}

} // namespace moonlite::script
