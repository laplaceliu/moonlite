#include "project_scaffold.hpp"

#include "scene_text.hpp"
#include "moonlite/script/luau_vm.hpp"

#include <cstdio>
#include <filesystem>
#include <string_view>
#include <vector>

namespace moonlite::forge {

namespace {

bool write_text_file(const std::filesystem::path& p, std::string_view text) noexcept {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::FILE* f = std::fopen(p.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = text.empty() || std::fwrite(text.data(), 1, text.size(), f) == text.size();
    std::fclose(f);
    return ok;
}

std::string main_luau(std::string_view title) {
    std::string s;
    s += "-- " + std::string(title) + " - MoonLite Luau project.\n";
    s += "-- Run with:  moonlite_app_runner . --frames 600\n";
    s += "-- Watch with: forge watch .   (scripts, scenes, materials and shaders hot-reload)\n";
    s += "\n";
    s += "local M = {}\n";
    s += "\n";
    s += "function M.on_init()\n";
    s += "    persistent.frames = 0\n";
    s += "    persistent.fx_fired = false\n";
    s += "    moonlite.set_clear_color(0.02, 0.03, 0.05, 1.0)\n";
    s += "    moonlite.set_dir_light(0.3, -1.0, 0.2, 1.0, 0.96, 0.9, 1.6)\n";
    s += "    moonlite.load_scene(\"scenes/main.scene\")\n";
    s += "\n";
    s += "    local e = moonlite.spawn()\n";
    s += "    moonlite.add_transform(e, vector.create(0, 0.5, 0))\n";
    s += "    moonlite.add_mesh_renderer(e, 1, 1)\n";
    s += "    moonlite.add_material(e, 0.15, 0.75, 1.0, 0.3, 0.6, 0.1, 0.9, 1.4, 1.0)\n";
    s += "\n";
    s += "    moonlite.task(function()\n";
    s += "        moonlite.wait(1.0)\n";
    s += "        moonlite.emit_particles(0, 1, 0, 64, 1.0, 0.6, 0.2, 2.0, 8.0, 0.25, 1.2)\n";
    s += "        moonlite.play_tone(0, 1, 0, 440.0, 0.4, 0.7)\n";
    s += "        persistent.fx_fired = true\n";
    s += "    end)\n";
    s += "end\n";
    s += "\n";
    s += "function M.on_update(dt)\n";
    s += "    persistent.frames += 1\n";
    s += "    moonlite.draw_text(12, 28, 1.0, \"MoonLite\", 0.6, 0.95, 1.0, 1.0)\n";
    s += "end\n";
    s += "\n";
    s += "return M\n";
    return s;
}

std::string scene_txt(std::string_view title) {
    std::string s;
    s += "# " + std::string(title) + " - after editing, rebuild with:\n";
    s += "#   forge scene-build scenes/main.scene.txt scenes/main.scene\n";
    s += "\n";
    s += "scene Main\n";
    s += "\n";
    s += "entity Floor\n";
    s += "    pos 0 -0.25 0\n";
    s += "    scale 20 0.5 20\n";
    s += "    mesh 1 1 1\n";
    s += "    material 0.55 0.58 0.62 0.38 0.9 0.0 0.0 0.0 1.0\n";
    s += "    physics 1 0 10 0.25 10 0 0.2\n";
    s += "end\n";
    s += "\n";
    s += "entity Lamp\n";
    s += "    pos 0 3.5 0\n";
    s += "    mesh 1 1 1\n";
    s += "    scale 0.4 0.4 0.4\n";
    s += "    material 0.9 0.9 0.9 0.3 0.0 1.2 1.6 2.0 1.0\n";
    s += "    light 0.2 0.9 1.0 4.5 16 1\n";
    s += "end\n";
    return s;
}

std::string sourcemap_json(std::string_view title, std::string_view entry) {
    std::string s;
    s += "{\n";
    s += "  \"name\": \"" + std::string(title) + "\",\n";
    s += "  \"className\": \"DataModel\",\n";
    s += "  \"filePaths\": [\n";
    s += "    \"scripts/" + std::string(entry) + ".luau\"\n";
    s += "  ],\n";
    s += "  \"requirePathAliases\": {\n";
    s += "    \"" + std::string(entry) + "\": \"scripts/" + std::string(entry) + "\"\n";
    s += "  }\n";
    s += "}\n";
    return s;
}

std::string vscode_settings() {
    return "{\n"
           "  \"luau-lsp.require.mode\": \"sourcemap\",\n"
           "  \"luau-lsp.sourcemap.enabled\": true,\n"
           "  \"luau-lsp.sourcemap.sourcemapFile\": \"sourcemap.json\",\n"
           "  \"luau-lsp.types.definitionFiles\": [\n"
           "    \"moonlite.d.luau\"\n"
           "  ],\n"
           "  \"luau-lsp.completion.imports\": true,\n"
           "  \"luau-lsp.diagnostics.globals\": [\n"
           "    \"moonlite\",\n"
           "    \"persistent\"\n"
           "  ],\n"
           "  \"files.encoding\": \"utf8\",\n"
           "  \"files.eol\": \"\\n\"\n"
           "}\n";
}

std::string vscode_extensions() {
    return "{\n"
           "  \"recommendations\": [\n"
           "    \"JohnnyMorganz.luau-lsp\"\n"
           "  ]\n"
           "}\n";
}

std::string manifest_json(std::string_view title, std::string_view entry) {
    return "{\n"
           "  \"name\": \"" + std::string(title) + "\",\n"
           "  \"entry\": \"" + std::string(entry) + "\",\n"
           "  \"engine\": \"0.1\",\n"
           "  \"assets\": {\n"
           "    \"scripts\": \"scripts\",\n"
           "    \"scenes\": \"scenes\",\n"
           "    \"materials\": \"materials\",\n"
           "    \"shaders\": \"shaders\"\n"
           "  }\n"
           "}\n";
}

} // namespace

VoidResult scaffold_project(const ProjectScaffoldOptions& opts) noexcept {
    if (opts.dir.empty()) return make_error(ErrorCode::InvalidArgument, "project dir required");

    std::error_code ec;
    const std::filesystem::path root(opts.dir);
    if (std::filesystem::exists(root, ec)) {
        if (!std::filesystem::is_directory(root, ec)) {
            return make_error(ErrorCode::InvalidArgument, "target exists and is not a directory");
        }
        if (!std::filesystem::is_empty(root, ec)) {
            return make_error(ErrorCode::InvalidArgument, "target directory is not empty");
        }
    }
    std::filesystem::create_directories(root, ec);

    const std::filesystem::path entry_path = root / "scripts" / (opts.entry + ".luau");
    if (!write_text_file(entry_path, main_luau(opts.title))) {
        return make_error(ErrorCode::IoError, "failed to write " + entry_path.string());
    }
    const std::string scene_source = scene_txt(opts.title);
    if (!write_text_file(root / "scenes" / "main.scene.txt", scene_source)) {
        return make_error(ErrorCode::IoError, "failed to write scenes/main.scene.txt");
    }
    // Ship the compiled scene too, so the project runs without a build step. After editing the
    // text source re-run: forge scene-build scenes/main.scene.txt scenes/main.scene
    auto scene = parse_scene_text(scene_source);
    if (!scene) {
        return make_error(ErrorCode::InvalidArgument, "scaffold scene template is invalid");
    }
    const std::vector<std::byte> scene_bin = scene->serialize_binary();
    if (!write_text_file(root / "scenes" / "main.scene",
                         std::string_view(reinterpret_cast<const char*>(scene_bin.data()),
                                          scene_bin.size()))) {
        return make_error(ErrorCode::IoError, "failed to write scenes/main.scene");
    }
    if (!write_text_file(root / "moonlite.d.luau", script::LuauVm::generate_d_luau())) {
        return make_error(ErrorCode::IoError, "failed to write moonlite.d.luau");
    }
    if (!write_text_file(root / "sourcemap.json", sourcemap_json(opts.title, opts.entry))) {
        return make_error(ErrorCode::IoError, "failed to write sourcemap.json");
    }
    if (!write_text_file(root / ".vscode" / "settings.json", vscode_settings())) {
        return make_error(ErrorCode::IoError, "failed to write .vscode/settings.json");
    }
    if (!write_text_file(root / ".vscode" / "extensions.json", vscode_extensions())) {
        return make_error(ErrorCode::IoError, "failed to write .vscode/extensions.json");
    }
    if (!write_text_file(root / "moonlite.json", manifest_json(opts.title, opts.entry))) {
        return make_error(ErrorCode::IoError, "failed to write moonlite.json");
    }
    return {};
}

} // namespace moonlite::forge
