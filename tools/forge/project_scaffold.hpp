#pragma once

#include "moonlite/core/error.hpp"

#include <string>

namespace moonlite::forge {

// One-command project scaffold for `forge new <dir> [--name Title]`.
// Writes a ready-to-edit project with everything luau-lsp needs in VS Code:
//   scripts/main.luau, scenes/main.scene.txt + the compiled scenes/main.scene,
//   moonlite.d.luau (engine type definitions),
//   sourcemap.json (VFS-style require resolution), .vscode/settings.json + extensions.json,
//   and moonlite.json (project manifest).
struct ProjectScaffoldOptions {
    std::string dir;
    std::string title{"MoonLite Game"};
    std::string entry{"main"};
};

VoidResult scaffold_project(const ProjectScaffoldOptions& opts) noexcept;

} // namespace moonlite::forge
