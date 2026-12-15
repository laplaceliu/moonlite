#pragma once

#include <string>

namespace moonlite::editor {

// Serializes the ecs static reflection table to the stable JSON schema consumed by the
// Studio Inspector (via ml_studio_wasm_get_schema). Schema version is bumped whenever the
// JSON structure changes incompatibly.
std::string export_reflection_schema_json() noexcept;

} // namespace moonlite::editor
