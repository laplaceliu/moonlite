#include "daemon.hpp"
#include "asset_database_service.hpp"

#include "moonlite/runtime/asset_database.hpp"

#include <stb_image.h>
#include <stb_image_write.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define DAEMON_CHECK(expr)                                                        \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "DAEMON CHECK FAILED: %s (%s:%d)\n", #expr,      \
                         __FILE__, __LINE__);                                     \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

std::string json_escape(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    return out;
}

bool write_text(const std::filesystem::path& path, std::string_view text) {
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = text.empty() || std::fwrite(text.data(), 1, text.size(), f) == text.size();
    std::fclose(f);
    return ok;
}

std::string read_text(const std::filesystem::path& path) {
    std::string out;
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (!f) return out;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

} // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "moonlite_forge_daemon_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const std::string root_json = json_escape(root.generic_string());

    moonlite::forge::DaemonServer server(root.string());

    // Framing helpers
    {
        const std::string framed = moonlite::forge::DaemonServer::frame("{\"id\":1}");
        size_t consumed = 0;
        std::string body;
        DAEMON_CHECK(moonlite::forge::DaemonServer::unframe_one(framed + "extra", consumed, body));
        DAEMON_CHECK(body == "{\"id\":1}");
        DAEMON_CHECK(consumed == framed.size());
    }

    // daemon.hello
    {
        const std::string resp = server.handle_json(
            R"({"jsonrpc":"2.0","id":1,"method":"daemon.hello","params":{}})");
        DAEMON_CHECK(resp.find("\"protocolVersion\":1") != std::string::npos);
        DAEMON_CHECK(resp.find("\"shader.compile\"") != std::string::npos);
        DAEMON_CHECK(resp.find("\"watch\"") != std::string::npos);
        DAEMON_CHECK(resp.find("\"asset.importTexture\"") != std::string::npos);
    }

    // types.generate writes the declaration file
    {
        const fs::path dts_path = root / "generated.d.luau";
        const std::string req =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"types.generate\",\"params\":{\"outPath\":\"" +
            json_escape(dts_path.generic_string()) + "\"}}";
        const std::string resp = server.handle_json(req);
        DAEMON_CHECK(resp.find("\"bytes\":") != std::string::npos);
        const std::string dts = read_text(dts_path);
        DAEMON_CHECK(dts.find("export type InputState") != std::string::npos);
    }

    // script.compile returns base64 bytecode
    {
        const std::string resp = server.handle_json(
            R"({"jsonrpc":"2.0","id":3,"method":"script.compile","params":{"source":"local x = 1\nreturn x\n"}})");
        DAEMON_CHECK(resp.find("\"bytecodeBase64\":\"") != std::string::npos);
    }

    // watch.start -> create .scene file -> watch.changed notification
    {
        const std::string start_req =
            "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"watch.start\",\"params\":{\"root\":\"" +
            root_json + "\",\"patterns\":[\".scene\"]}}";
        const std::string resp = server.handle_json(start_req);
        DAEMON_CHECK(resp.find("\"watchId\":") != std::string::npos);
        uint32_t watch_id = 0;
        const size_t pos = resp.find("\"watchId\":");
        if (pos != std::string::npos) {
            watch_id = static_cast<uint32_t>(std::strtoul(resp.c_str() + pos + 10, nullptr, 10));
        }
        DAEMON_CHECK(watch_id > 0);
        DAEMON_CHECK(write_text(root / "watched.scene", "MSCN-test-bytes"));

        bool got = false;
        for (int i = 0; i < 40 && !got; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            for (const auto& note : server.drain_notifications()) {
                if (note.find("\"watch.changed\"") != std::string::npos &&
                    note.find("watched.scene") != std::string::npos) {
                    got = true;
                    break;
                }
            }
        }
        DAEMON_CHECK(got);

        const std::string stop_req =
            "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"watch.stop\",\"params\":{\"watchId\":" +
            std::to_string(watch_id) + "}}";
        const std::string stop_resp = server.handle_json(stop_req);
        DAEMON_CHECK(stop_resp.find("\"result\":{}") != std::string::npos);
    }

    // asset.scan lists asset records with GUID/thumbnail for the Renderer Asset Browser.
    {
        const std::string resp = server.handle_json(
            R"({"jsonrpc":"2.0","id":11,"method":"asset.scan","params":{}})");
        DAEMON_CHECK(resp.find("\"assets\":[") != std::string::npos);
        DAEMON_CHECK(resp.find("watched.scene") != std::string::npos);
        DAEMON_CHECK(resp.find("\"guid\":\"") != std::string::npos);
        DAEMON_CHECK(resp.find("\"thumbnail\":\".moonlite/thumbs/") != std::string::npos);
    }

    // Error paths
    {
        const std::string missing = server.handle_json(
            R"({"jsonrpc":"2.0","id":6,"method":"shader.compile","params":{"sourcePath":"/no/such/file.slang"}})");
        DAEMON_CHECK(missing.find("-32002") != std::string::npos);
        const std::string unknown = server.handle_json(
            R"({"jsonrpc":"2.0","id":7,"method":"nope.method","params":{}})");
        DAEMON_CHECK(unknown.find("-32601") != std::string::npos);
    }

    // AssetDatabase .meta GUID / BLAKE3 / thumbnail / rename behavior
    {
        const fs::path asset_root = root / "asset_db_workspace";
        fs::create_directories(asset_root, ec);
        std::vector<uint8_t> pixels(32 * 32 * 4);
        for (size_t i = 0; i < pixels.size(); i += 4) {
            pixels[i + 0] = 200;
            pixels[i + 1] = 80;
            pixels[i + 2] = 40;
            pixels[i + 3] = 255;
        }
        const fs::path png_path = asset_root / "hero.png";
        DAEMON_CHECK(stbi_write_png(png_path.string().c_str(), 32, 32, 4, pixels.data(), 32 * 4) != 0);

        std::string guid;
        {
            moonlite::forge::AssetDatabase db(asset_root);
            auto stats = db.scan();
            DAEMON_CHECK(stats.total == 1);
            DAEMON_CHECK(stats.created_meta == 1);
            guid = db.guid_for_path(png_path);
            DAEMON_CHECK(moonlite::asset::is_valid_asset_guid(guid));
            const auto* rec = db.find_by_guid(guid);
            DAEMON_CHECK(rec != nullptr);
            if (rec) {
                DAEMON_CHECK(rec->type == "texture.image");
                DAEMON_CHECK(rec->blake3.size() == 64);
                DAEMON_CHECK(fs::exists(png_path.string() + ".meta"));
                const fs::path thumb_path = asset_root / rec->thumbnail;
                DAEMON_CHECK(fs::exists(thumb_path));
                int w = 0, h = 0, comp = 0;
                stbi_uc* thumb = stbi_load(thumb_path.string().c_str(), &w, &h, &comp, 4);
                DAEMON_CHECK(thumb != nullptr && w == 128 && h == 128);
                if (thumb) stbi_image_free(thumb);
            }
            const std::string old_hash = rec ? rec->blake3 : "";
            pixels[0] ^= 0xff;
            DAEMON_CHECK(stbi_write_png(png_path.string().c_str(), 32, 32, 4, pixels.data(), 32 * 4) != 0);
            bool changed = false;
            DAEMON_CHECK(db.refresh_asset(png_path, &changed));
            DAEMON_CHECK(changed);
            const auto* rec2 = db.find_by_guid(guid);
            DAEMON_CHECK(rec2 != nullptr && rec2->blake3 != old_hash);
            DAEMON_CHECK(db.guid_for_path(png_path) == guid);

            // Missing .meta can be regenerated without changing the known GUID.
            fs::remove(png_path.string() + ".meta", ec);
            DAEMON_CHECK(db.ensure_meta(png_path));
            DAEMON_CHECK(fs::exists(png_path.string() + ".meta"));
            DAEMON_CHECK(db.guid_for_path(png_path) == guid);

            // PNG -> KTX2 import generates its own .meta + thumbnail.
            auto imported = db.import_texture(png_path, asset_root / "textures");
            DAEMON_CHECK(imported.has_value());
            if (imported) {
                DAEMON_CHECK(moonlite::asset::is_valid_asset_guid(imported->guid));
                DAEMON_CHECK(imported->guid != guid);
                DAEMON_CHECK(fs::exists(asset_root / imported->path));
                DAEMON_CHECK(fs::exists(asset_root / (imported->path + ".meta")));
                DAEMON_CHECK(!imported->thumbnail.empty());
            }
        }

        // Moving an asset together with its .meta keeps the GUID resolvable at the new path.
        fs::create_directories(asset_root / "moved", ec);
        fs::rename(png_path, asset_root / "moved" / "renamed.png", ec);
        DAEMON_CHECK(!ec);
        fs::rename(png_path.string() + ".meta", (asset_root / "moved" / "renamed.png").string() + ".meta", ec);
        DAEMON_CHECK(!ec);
        moonlite::forge::AssetDatabase moved_db(asset_root);
        (void)moved_db.scan();
        const auto* moved = moved_db.find_by_guid(guid);
        DAEMON_CHECK(moved != nullptr);
        DAEMON_CHECK(moved_db.path_for_guid(guid) == "moved/renamed.png");
    }

    // publish.bundle produces a content-addressed .gpak with an SRI manifest
    {
        const fs::path proj = root / "publish_project";
        fs::create_directories(proj / "scripts", ec);
        DAEMON_CHECK(write_text(proj / "scripts" / "main.luau", "return {}\n"));
        const fs::path out_dir = root / "publish_out";
        const std::string req =
            "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"publish.bundle\",\"params\":{\"projectDir\":\"" +
            json_escape(proj.generic_string()) + "\",\"outDir\":\"" +
            json_escape(out_dir.generic_string()) + "\",\"entry\":\"main\"}}";
        const std::string resp = server.handle_json(req);
        DAEMON_CHECK(resp.find("\"gpakChunks\":") != std::string::npos);
        DAEMON_CHECK(resp.find("\"integrity\":\"blake3-") != std::string::npos);
        DAEMON_CHECK(fs::exists(out_dir / "game.gpak"));
        DAEMON_CHECK(fs::exists(out_dir / "publish_manifest.json"));
        const std::string manifest = read_text(out_dir / "publish_manifest.json");
        DAEMON_CHECK(manifest.find("\"integrity\": \"blake3-") != std::string::npos);
        DAEMON_CHECK(manifest.find("\"fastcdc_chunks\": [") != std::string::npos);
    }

    // daemon.shutdown
    {
        const std::string resp = server.handle_json(
            R"({"jsonrpc":"2.0","id":8,"method":"daemon.shutdown","params":{}})");
        DAEMON_CHECK(resp.find("\"result\":{}") != std::string::npos);
        DAEMON_CHECK(server.shutdown_requested());
    }

    fs::remove_all(root, ec);
    if (g_failures > 0) {
        std::fprintf(stderr, "\nFORGE DAEMON FAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("ALL FORGE DAEMON TESTS PASSED!\n");
    return 0;
}
