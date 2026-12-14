#include "asset_importer.hpp"
#include "hot_reload_ws.hpp"
#include "scene_editor.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/gpak.hpp"

#include <chrono>
#include <cstdio>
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
        "  forge import-gltf <in.gltf|glb> <out_dir>\n"
        "  forge pack <input_dir> <out.gpak> [entry_module]\n"
        "  forge publish <project_dir> <out_dir> [entry_module]\n"
        "  forge inspect <file.gpak>\n"
        "  forge watch <project_dir> [port]\n");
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

    if (cmd == "import-gltf" && argc >= 4) {
        auto sum = moonlite::forge::import_gltf_to_dir(argv[2], argv[3]);
        if (!sum) {
            std::fprintf(stderr, "glTF import failed: %.*s\n",
                         static_cast<int>(sum.error().message.size()), sum.error().message.data());
            return 1;
        }
        std::printf("Imported %s -> %s (meshes=%u anims=%u textures=%u)\n",
                    argv[2], argv[3], sum->meshes_exported, sum->animations_exported, sum->textures_exported);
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

    if (cmd == "watch" && argc >= 3) {
        const uint16_t port = (argc >= 4) ? static_cast<uint16_t>(std::strtoul(argv[3], nullptr, 10)) : 9455;
        moonlite::forge::HotReloadWsServer server;
        if (auto r = server.start(argv[2], port); !r) {
            std::fprintf(stderr, "Failed to start WebSocket watch server\n");
            return 1;
        }
        std::printf("MoonLite Forge WebSocket Hot-Reload listening on ws://127.0.0.1:%u watching %s\n",
                    server.bound_port(), argv[2]);
        while (server.is_running()) {
            const uint32_t pushed = server.poll_once_and_broadcast();
            if (pushed > 0) {
                std::printf("Pushed %u hot-reloaded Luau module(s)\n", pushed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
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
