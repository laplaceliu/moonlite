#include "moonlite/ecs/components.hpp"

namespace moonlite {

ComponentRegistry& ComponentRegistry::instance() noexcept {
    static ComponentRegistry reg;
    return reg;
}

ComponentId ComponentRegistry::register_type(size_t size, size_t alignment, const char* name) noexcept {
    const ComponentId id = static_cast<ComponentId>(types_.size() + 1);
    types_.push_back(ComponentTypeInfo{id, size, alignment, name ? name : ""});
    return id;
}

const ComponentTypeInfo* ComponentRegistry::find(ComponentId id) const noexcept {
    if (id == 0 || id > types_.size()) return nullptr;
    return &types_[id - 1];
}

} // namespace moonlite
