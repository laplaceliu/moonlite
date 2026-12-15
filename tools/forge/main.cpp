#include "asset_importer.hpp"
#include "daemon.hpp"
#include "daemon_ws.hpp"
#if defined(MOONLITE_HAS_EDITOR_HARNESS) && MOONLITE_HAS_EDITOR_HARNESS
#include "editor_app.hpp"
#endif
#include "hot_reload_ws.hpp"
#include "scene_editor.hpp"
#include "project_scaffold.hpp"
#include "scene_text.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/script/dap_server.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/gpak.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

bool read_file_bytes(const std::string& path, std::vector<std::byte>& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::rewind(f);
    if (sz < 0) {
        std::fclose(f);
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0 && std::fread(out.data(), 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    return true;
}

bool write_file_bytes(const std::string& path, std::span<const std::byte> data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    if (!data.empty() && std::fwrite(data.data(), 1, data.size(), f) != data.size()) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    return true;
}

void print_usage() {
    std::printf(
        "MoonLite Forge CLI\n"
        "Usage:\n"
        "  forge gen-types <out.d.luau>\n"
        "  forge compile <in.luau> <out.luauc>\n"
        "  forge embed-luau <in.luau> <out.hpp> <namespace::symbol>\n"
        "  forge import-gltf <in.gltf|glb> <out_dir> [--compress bc7|astc]\n"
        "  forge pack <input_dir> <out.gpak> [entry_module]\n"
        "  forge publish <project_dir> <out_dir> [entry_module]\n"
        "  forge inspect <file.gpak>\n"
        "  forge watch <project_dir> [port]   (DEPRECATED legacy binary hot reload; use forge daemon)\n"
        "  forge daemon [--workspace dir] [--transport stdio|ws] [--port N]   (JSON-RPC asset/shader/watch daemon)\n"
        "  forge scene-build <in.scene.txt> <out.scene>\n"
        "  forge sign-mod <in.luau> <out.mlmod> <signing_key>   (MLSG signed UGC bytecode)\n"
        "  forge debug <project_dir> <module> [--fn on_update] [--break line]...\n"
        "  forge new <project_dir> [--name Title] [--entry main]   (VS Code luau-lsp scaffold)\n"
        "  forge editor <project_dir> [--scene path] [--frames N]   (DEPRECATED headless smoke; use MoonLite Studio; harness via MOONLITE_BUILD_EDITOR_HARNESS=ON)\n"
        "  forge dap <project_dir> <module> [--fn on_update] [--dt 0.0166667]   (DAP over stdio)\n");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 1;
    }

    const std::string cmd = argv[1];

    if (cmd == "gen-types" && argc >= 3) {
        const std::string dts = moonlite::script::LuauVm::generate_d_luau();
        if (!write_file_bytes(argv[2], std::as_bytes(std::span{dts.data(), dts.size()}))) {
            std::fprintf(stderr, "Failed to write %s\n", argv[2]);
            return 1;
        }
        std::printf("Generated %s (%zu bytes)\n", argv[2], dts.size());
        return 0;
    }

    if (cmd == "compile" && argc >= 4) {
        std::vector<std::byte> src;
        if (!read_file_bytes(argv[2], src)) {
            std::fprintf(stderr, "Failed to read %s\n", argv[2]);
            return 1;
        }
        auto bc = moonlite::script::LuauVm::compile_source(
            std::string_view(reinterpret_cast<const char*>(src.data()), src.size()), 2);
        if (!bc) {
            std::fprintf(stderr, "Compile error: %.*s\n",
                         static_cast<int>(bc.error().message.size()), bc.error().message.data());
            return 1;
        }
        if (!write_file_bytes(argv[3], *bc)) {
            std::fprintf(stderr, "Failed to write %s\n", argv[3]);
            return 1;
        }
        std::printf("Compiled %s -> %s (%zu bytes)\n", argv[2], argv[3], bc->size());
        return 0;
    }

    if (cmd == "embed-luau" && argc >= 5) {
        // Embeds a Luau module as source + precompiled bytecode in a C++ header so runtime builds
        // without the Luau compiler (production WASM) can still install it into the sandbox.
        std::vector<std::byte> src;
        if (!read_file_bytes(argv[2], src)) {
            std::fprintf(stderr, "Failed to read %s\n", argv[2]);
            return 1;
        }
        const std::string_view source(reinterpret_cast<const char*>(src.data()), src.size());
        auto bc = moonlite::script::LuauVm::compile_source(source, 1);
        if (!bc) {
            std::fprintf(stderr, "Compile error: %.*s\n",
                         static_cast<int>(bc.error().message.size()), bc.error().message.data());
            return 1;
        }

        const std::string symbol = argv[4];
        const size_t ns_pos = symbol.rfind("::");
        const std::string ns = (ns_pos == std::string::npos) ? std::string() : symbol.substr(0, ns_pos);
        const std::string name = (ns_pos == std::string::npos) ? symbol : symbol.substr(ns_pos + 2);

        std::string header;
        header += "// Auto-generated by forge embed-luau from " + std::string(argv[2]) + ". Do not edit.\n";
        header += "#pragma once\n\n";
        header += "#include <cstddef>\n\n";
        if (!ns.empty()) header += "namespace " + ns + " {\n\n";
        header += "inline constexpr const char " + name + "Source[] = R\"MLUA(" + std::string(source) + ")MLUA\";\n\n";
        header += "inline constexpr unsigned char " + name + "Bytecode[] = {\n";
        for (size_t i = 0; i < bc->size(); ++i) {
            char byte_txt[8];
            std::snprintf(byte_txt, sizeof(byte_txt), "0x%02X,", static_cast<unsigned>((*bc)[i]));
            header += byte_txt;
            header += ((i % 16u) == 15u) ? "\n" : " ";
        }
        header += "\n};\n\n";
        if (!ns.empty()) header += "} // namespace " + ns + "\n";

        if (!write_file_bytes(argv[3], std::as_bytes(std::span{header.data(), header.size()}))) {
            std::fprintf(stderr, "Failed to write %s\n", argv[3]);
            return 1;
        }
        std::printf("Embedded %s -> %s (%zu bytecode bytes)\n", argv[2], argv[3], bc->size());
        return 0;
    }

    if (cmd == "import-gltf" && argc >= 4) {
        moonlite::render::Ktx2Compression compression = moonlite::render::Ktx2Compression::None;
        for (int i = 4; i < argc; ++i) {
            if (std::strcmp(argv[i], "--compress") == 0 && i + 1 < argc) {
                const std::string mode = argv[++i];
                if (mode == "bc7") compression = moonlite::render::Ktx2Compression::BC7;
                else if (mode == "astc") compression = moonlite::render::Ktx2Compression::ASTC4x4;
                else if (mode == "none" || mode == "rgba8") compression = moonlite::render::Ktx2Compression::None;
                else {
                    print_usage();
                    return 1;
                }
            } else {
                print_usage();
                return 1;
            }
        }
        auto sum = moonlite::forge::import_gltf_to_dir(argv[2], argv[3], compression);
        if (!sum) {
            std::fprintf(stderr, "glTF import failed: %.*s\n",
                         static_cast<int>(sum.error().message.size()), sum.error().message.data());
            return 1;
        }
        std::printf("Imported %s -> %s (meshes=%u anims=%u textures=%u materials=%u)\n",
                    argv[2], argv[3], sum->meshes_exported, sum->animations_exported,
                    sum->textures_exported, sum->materials_exported);
        return 0;
    }

    if (cmd == "pack" && argc >= 4) {
        const std::filesystem::path root(argv[2]);
        if (!std::filesystem::exists(root)) {
            std::fprintf(stderr, "Input dir does not exist: %s\n", argv[2]);
            return 1;
        }

        moonlite::GpakBuildInput input;
        input.manifest.engine_major = 0;
        input.manifest.engine_minor = 1;
        input.manifest.api_version = 1;
        input.manifest.bytecode_version = 6;
        input.manifest.entry_module = (argc >= 5) ? argv[4] : "main";
        input.manifest.title = "MoonLite Game";

        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
            if (!entry.is_regular_file()) continue;
            const auto rel = std::filesystem::relative(entry.path(), root, ec);
            std::vector<std::byte> bytes;
            if (!read_file_bytes(entry.path().string(), bytes)) continue;

            std::string vpath = rel.generic_string();
            auto prio = moonlite::ChunkPriority::Essential;
            if (entry.path().extension() == ".luau") {
                auto bc = moonlite::script::LuauVm::compile_source(
                    std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), 2);
                if (!bc) {
                    std::fprintf(stderr, "Luau compile error in %s\n", vpath.c_str());
                    return 1;
                }
                bytes = std::move(*bc);
                vpath += "c"; // .luauc
                prio = moonlite::ChunkPriority::Bytecode;
            } else if (entry.path().extension() == ".ktx2" || entry.path().extension() == ".mesh") {
                prio = moonlite::ChunkPriority::Streaming;
            }
            input.chunks.push_back(moonlite::GpakInputChunk{std::move(vpath), prio, std::move(bytes)});
        }

        auto packed = moonlite::GpakPackage::pack(input);
        if (!packed) {
            std::fprintf(stderr, "Pack failed\n");
            return 1;
        }
        if (!write_file_bytes(argv[3], *packed)) {
            std::fprintf(stderr, "Failed to write %s\n", argv[3]);
            return 1;
        }
        std::printf("Packed %zu chunks into %s (%zu bytes)\n",
                    input.chunks.size(), argv[3], packed->size());
        return 0;
    }

    if (cmd == "new" && argc >= 3) {
        moonlite::forge::ProjectScaffoldOptions opts;
        opts.dir = argv[2];
        for (int i = 3; i < argc; ++i) {
            if (std::strcmp(argv[i], "--name") == 0 && i + 1 < argc) {
                opts.title = argv[++i];
            } else if (std::strcmp(argv[i], "--entry") == 0 && i + 1 < argc) {
                opts.entry = argv[++i];
            } else {
                print_usage();
                return 1;
            }
        }
        if (auto r = moonlite::forge::scaffold_project(opts); !r) {
            std::fprintf(stderr, "forge new failed: %.*s\n",
                         static_cast<int>(r.error().message.size()), r.error().message.data());
            return 1;
        }
        std::printf("Created MoonLite project in %s\n", opts.dir.c_str());
        std::printf("  scripts/%s.luau        entry module\n", opts.entry.c_str());
        std::printf("  scenes/main.scene       MSCN v2 scene document\n");
        std::printf("  moonlite.d.luau        engine type definitions for luau-lsp\n");
        std::printf("  sourcemap.json         require resolution for luau-lsp\n");
        std::printf("  .vscode/               settings + recommended extensions\n");
        std::printf("Open the folder in VS Code and install the recommended luau-lsp extension.\n");
        return 0;
    }

    if (cmd == "scene-build" && argc >= 4) {
        std::vector<std::byte> src;
        if (!read_file_bytes(argv[2], src)) {
            std::fprintf(stderr, "Failed to read %s\n", argv[2]);
            return 1;
        }
        auto scene = moonlite::forge::parse_scene_text(
            std::string_view(reinterpret_cast<const char*>(src.data()), src.size()));
        if (!scene) {
            std::fprintf(stderr, "Scene text error: %.*s\n",
                         static_cast<int>(scene.error().message.size()), scene.error().message.data());
            return 1;
        }
        const auto bin = scene->serialize_binary();
        if (!write_file_bytes(argv[3], bin)) {
            std::fprintf(stderr, "Failed to write %s\n", argv[3]);
            return 1;
        }
        std::printf("Built scene '%s' (%zu entities) -> %s (%zu bytes)\n", scene->name.c_str(),
                    scene->entities.size(), argv[3], bin.size());
        return 0;
    }

    if (cmd == "inspect" && argc >= 3) {
        auto pkg = moonlite::GpakPackage::open_from_file(argv[2]);
        if (!pkg) {
            std::fprintf(stderr, "Failed to open %s\n", argv[2]);
            return 1;
        }
        const auto& m = pkg->manifest();
        std::printf("MoonLite .gpak: title='%s' engine=%u.%u api=%u bytecode=%u entry='%s' chunks=%zu\n",
                    m.title.c_str(), m.engine_major, m.engine_minor, m.api_version,
                    m.bytecode_version, m.entry_module.c_str(), pkg->entries().size());
        for (const auto& e : pkg->entries()) {
            std::printf("  [%llu] %-40s prio=%u size=%llu\n",
                        static_cast<unsigned long long>(e.asset_id),
                        e.path.c_str(),
                        static_cast<unsigned>(e.priority),
                        static_cast<unsigned long long>(e.size));
        }
        auto v = pkg->verify_all();
        std::printf("Integrity (BLAKE3-256): %s\n", v ? "OK" : "FAILED");
        return v ? 0 : 1;
    }

    if (cmd == "daemon") {
        std::string workspace;
        std::string transport = "stdio";
        uint16_t port = 9455;
        for (int i = 2; i < argc; ++i) {
            if (std::strcmp(argv[i], "--workspace") == 0 && i + 1 < argc) {
                workspace = argv[++i];
            } else if (std::strcmp(argv[i], "--transport") == 0 && i + 1 < argc) {
                transport = argv[++i];
            } else if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
                port = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
            } else {
                print_usage();
                return 1;
            }
        }
        if (transport == "ws" || transport == "websocket") {
            return moonlite::forge::run_ws_daemon(workspace, port);
        }
        if (transport != "stdio") {
            std::fprintf(stderr, "forge daemon: unsupported transport '%s' (expected stdio or ws)\n", transport.c_str());
            return 1;
        }
        return moonlite::forge::run_stdio_daemon(workspace);
    }

    if (cmd == "watch" && argc >= 3) {
        std::fprintf(stderr, "forge watch is deprecated: migrate to `forge daemon` (watch.start/watch.changed).\n");
        const uint16_t port = (argc >= 4) ? static_cast<uint16_t>(std::strtoul(argv[3], nullptr, 10)) : 9455;
        moonlite::forge::HotReloadWsServer server;
        if (auto r = server.start(argv[2], port); !r) {
            std::fprintf(stderr, "Failed to start WebSocket watch server\n");
            return 1;
        }
        std::printf("MoonLite Forge WebSocket Hot-Reload listening on ws://127.0.0.1:%u watching %s\n",
                    server.bound_port(), argv[2]);
        std::printf("Assets: .luau (bytecode), .scene, .mat, .slang (slangc: %s)\n", server.slangc().c_str());
        while (server.is_running()) {
            const uint32_t pushed = server.poll_once_and_broadcast();
            if (pushed > 0) {
                std::printf("Pushed %u hot-reloaded asset(s)\n", pushed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return 0;
    }

    if (cmd == "sign-mod" && argc >= 5) {
        std::vector<std::byte> source_bytes;
        if (!read_file_bytes(argv[2], source_bytes)) {
            std::fprintf(stderr, "Failed to read %s\n", argv[2]);
            return 1;
        }
        const std::string_view source(reinterpret_cast<const char*>(source_bytes.data()), source_bytes.size());
        auto bytecode = moonlite::script::LuauVm::compile_source(source, 1);
        if (!bytecode) {
            std::fprintf(stderr, "Luau compile failed for %s\n", argv[2]);
            return 1;
        }
        const moonlite::Hash256 key = moonlite::blake3_256(argv[4]);
        const std::vector<std::byte> signed_packet =
            moonlite::script::LuauVm::sign_bytecode(key, *bytecode);
        if (!write_file_bytes(argv[3], signed_packet)) {
            std::fprintf(stderr, "Failed to write %s\n", argv[3]);
            return 1;
        }
        std::printf("Signed mod %s -> %s (%zu bytes, MLSG)\n", argv[2], argv[3], signed_packet.size());
        return 0;
    }

    if (cmd == "editor" && argc >= 3) {
        std::fprintf(stderr, "forge editor is deprecated: MoonLite Studio drives the viewport through moonlite_studio.wasm.\n");
#if defined(MOONLITE_HAS_EDITOR_HARNESS) && MOONLITE_HAS_EDITOR_HARNESS
        moonlite::forge::EditorOptions opts;
        opts.project_dir = argv[2];
        for (int i = 3; i < argc; ++i) {
            if (std::strcmp(argv[i], "--sdl") == 0) {
                opts.use_sdl = true;
            } else if (std::strcmp(argv[i], "--no-gpu") == 0) {
                opts.enable_webgpu = false;
            } else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
                opts.scene_path = argv[++i];
            } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
                opts.max_frames = std::atoi(argv[++i]);
            } else {
                print_usage();
                return 1;
            }
        }
        moonlite::forge::EditorApp app;
        if (auto r = app.initialize(std::move(opts)); !r) {
            std::fprintf(stderr, "Editor init failed: %.*s\n",
                         static_cast<int>(r.error().message.size()), r.error().message.data());
            return 1;
        }
        int frames = 0;
        const int limit = app.options().max_frames;
        while (app.poll_events()) {
            app.frame(1.0 / 60.0);
            ++frames;
            if (limit > 0 && frames >= limit) break;
        }
        std::printf("Forge editor session finished: frames=%d entities=%zu scene='%s' host=%.*s\n",
                    frames, app.editor().hierarchy().size(), app.scene_path().c_str(),
                    static_cast<int>(app.host().host_name().size()), app.host().host_name().data());
        return 0;
#else
        const std::string project_dir = argv[2];
        std::string scene_path = "scenes/main.scene";
        int max_frames = 1;
        for (int i = 3; i < argc; ++i) {
            if (std::strcmp(argv[i], "--sdl") == 0 || std::strcmp(argv[i], "--no-gpu") == 0) {
                continue; // headless mode ignores presentation/GPU flags
            } else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
                scene_path = argv[++i];
            } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
                max_frames = std::atoi(argv[++i]);
            } else {
                print_usage();
                return 1;
            }
        }
        moonlite::Vfs vfs;
        vfs.mount_host_root(project_dir);
        moonlite::EcsWorld world;
        moonlite::editor::EditorSession session(world);
        bool loaded = false;
        if (auto bytes = vfs.read_file(scene_path)) {
            if (auto asset = moonlite::SceneAsset::deserialize_binary(*bytes)) {
                session.load_scene(moonlite::editor::SceneDocument::from_scene_asset(*asset));
                loaded = true;
            }
        }
        if (!loaded) {
            (void)session.create_entity(
                "Cube", moonlite::Transform{{0.0f, 1.0f, 0.0f}, moonlite::Quat::identity(), {1.0f, 1.0f, 1.0f}, 1});
        }
        const int limit = max_frames > 0 ? max_frames : 1;
        for (int i = 0; i < limit; ++i) {
            world.flush_commands();
        }
        auto snapshot = session.capture_scene("HeadlessSmoke");
        auto snapshot_bytes = snapshot.serialize();
        if (!snapshot_bytes) {
            std::fprintf(stderr, "Headless editor snapshot failed\n");
            return 1;
        }
        std::printf("Forge headless editor finished: frames=%d entities=%zu scene='%s' loaded=%d\n",
                    limit, session.hierarchy().size(), scene_path.c_str(), loaded ? 1 : 0);
        return 0;
#endif
    }

    if (cmd == "debug" && argc >= 4) {
        const std::string project_dir = argv[2];
        const std::string module = argv[3];
        std::string fn = "on_update";
        std::vector<uint32_t> break_lines;
        for (int i = 4; i < argc; ++i) {
            if (std::strcmp(argv[i], "--fn") == 0 && i + 1 < argc) {
                fn = argv[++i];
            } else if (std::strcmp(argv[i], "--break") == 0 && i + 1 < argc) {
                const unsigned long line = std::strtoul(argv[++i], nullptr, 10);
                if (line > 0) break_lines.push_back(static_cast<uint32_t>(line));
            }
        }
        moonlite::EcsWorld world;
        moonlite::Vfs vfs;
        vfs.mount_host_root(project_dir);
        moonlite::script::LuauVm vm(world, vfs);
        auto init = vm.initialize();
        if (!init) {
            const auto msg = init.error().message;
            std::fprintf(stderr, "Debug VM init failed: %.*s\n",
                         static_cast<int>(msg.size()), msg.data());
            return 1;
        }
        vm.set_debugger_enabled(true);
        for (uint32_t line : break_lines) (void)vm.add_breakpoint(module, line);
        int stops = 0;
        auto run_and_drain = [&](std::string_view fname, bool ignore_missing) -> bool {
            auto run = vm.call_module_function(module, fname, 0.0);
            if (!run && !vm.debug_paused()) {
                if (ignore_missing && run.error().code == moonlite::ErrorCode::NotFound) return true;
                const auto msg = run.error().message;
                std::fprintf(stderr, "Debug run failed: %.*s\n",
                             static_cast<int>(msg.size()), msg.data());
                return false;
            }
            while (vm.debug_paused() && stops < 64) {
                const auto& st = vm.debug_state();
                ++stops;
                std::printf("Stopped #%d at %s:%u\n", stops, st.chunk.c_str(), st.line);
                for (const auto& frame : st.stack) {
                    std::printf("  # %s:%u %s\n", frame.chunk.c_str(), frame.line,
                                frame.function.c_str());
                }
                for (const auto& local : st.locals) {
                    std::printf("  local %s = %s\n", local.name.c_str(), local.value.c_str());
                }
                auto cont = vm.debug_continue();
                if (!cont) {
                    const auto msg = cont.error().message;
                    std::fprintf(stderr, "Debug continue failed: %.*s\n",
                                 static_cast<int>(msg.size()), msg.data());
                    return false;
                }
            }
            return true;
        };
        if (!run_and_drain("on_init", true)) return 1;
        if (fn != "on_init" && !run_and_drain(fn, false)) return 1;
        std::printf("Debug session finished (%d stop(s))\n", stops);
        return 0;
    }

    if (cmd == "dap" && argc >= 4) {
        const std::string project_dir = argv[2];
        const std::string module = argv[3];
        std::string fn = "on_update";
        double dt = 1.0 / 60.0;
        for (int i = 4; i < argc; ++i) {
            if (std::strcmp(argv[i], "--fn") == 0 && i + 1 < argc) {
                fn = argv[++i];
            } else if (std::strcmp(argv[i], "--dt") == 0 && i + 1 < argc) {
                dt = std::strtod(argv[++i], nullptr);
            } else {
                print_usage();
                return 1;
            }
        }
        moonlite::EcsWorld world;
        moonlite::Vfs vfs;
        vfs.mount_host_root(project_dir);
        moonlite::script::LuauVm vm(world, vfs);
        auto init = vm.initialize();
        if (!init) {
            const auto msg = init.error().message;
            std::fprintf(stderr, "DAP VM init failed: %.*s\n", static_cast<int>(msg.size()), msg.data());
            return 1;
        }
        if (fn != "on_init") {
            auto init_run = vm.call_module_function(module, "on_init", 0.0);
            if (!init_run && init_run.error().code != moonlite::ErrorCode::NotFound) {
                const auto msg = init_run.error().message;
                std::fprintf(stderr, "DAP on_init failed: %.*s\n", static_cast<int>(msg.size()), msg.data());
                return 1;
            }
        }
        moonlite::script::DapSession dap(vm);
        dap.configure_launch(module, fn, dt);
        std::string inbuf;
        for (;;) {
            bool progressed = true;
            while (progressed && !inbuf.empty()) {
                progressed = false;
                size_t consumed = 0;
                auto body = moonlite::script::DapSession::unframe_one(inbuf, consumed);
                if (body) {
                    inbuf.erase(0, consumed);
                    const std::string out = dap.handle_json(*body);
                    if (!out.empty()) {
                        std::fwrite(out.data(), 1, out.size(), stdout);
                        std::fflush(stdout);
                    }
                    progressed = true;
                }
            }
            const int ch = std::fgetc(stdin);
            if (ch == EOF) break;
            inbuf.push_back(static_cast<char>(ch));
        }
        return 0;
    }

    if (cmd == "publish" && argc >= 4) {
        const std::string entry = (argc >= 5) ? argv[4] : "main";
        auto pub = moonlite::forge::publish_gpak_bundle(argv[2], argv[3], entry);
        if (!pub) {
            std::fprintf(stderr, "Publish failed: %.*s\n",
                         static_cast<int>(pub.error().message.size()), pub.error().message.data());
            return 1;
        }
        std::printf("Published %s -> %s (gpak_chunks=%u, fastcdc_chunks=%u, bytes=%llu, blake3=%s)\n",
                    argv[2], pub->gpak_path.c_str(), pub->gpak_chunks, pub->fastcdc_chunks,
                    static_cast<unsigned long long>(pub->total_bytes),
                    moonlite::hash_to_hex(pub->gpak_blake3).c_str());
        return 0;
    }

    print_usage();
    return 1;
}
