#include "moonlite/ecs/archetype.hpp"

#include <algorithm>

namespace moonlite {

bool ArchetypeSignature::contains(ComponentId id) const noexcept {
    return std::binary_search(ids.begin(), ids.end(), id);
}

ArchetypeSignature ArchetypeSignature::with_added(ComponentId id) const noexcept {
    ArchetypeSignature next = *this;
    auto it = std::lower_bound(next.ids.begin(), next.ids.end(), id);
    if (it == next.ids.end() || *it != id) {
        next.ids.insert(it, id);
    }
    return next;
}

ArchetypeSignature ArchetypeSignature::with_removed(ComponentId id) const noexcept {
    ArchetypeSignature next = *this;
    auto it = std::lower_bound(next.ids.begin(), next.ids.end(), id);
    if (it != next.ids.end() && *it == id) {
        next.ids.erase(it);
    }
    return next;
}

int32_t Archetype::find_column(ComponentId comp_id) const noexcept {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].id == comp_id) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

} // namespace moonlite
