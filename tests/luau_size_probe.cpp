#include "moonlite/ecs/world.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <cstdio>

int main() {
    moonlite::EcsWorld world;
    moonlite::Vfs vfs;
    moonlite::script::LuauVm vm(world, vfs);
    if (!vm.initialize()) {
        return 1;
    }
    const auto d = moonlite::script::LuauVm::generate_d_luau();
    std::printf("MoonLite Luau VM probe OK (api decl %zu bytes)\n", d.size());
    return 0;
}
