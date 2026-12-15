#include "daemon.hpp"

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

    // Error paths
    {
        const std::string missing = server.handle_json(
            R"({"jsonrpc":"2.0","id":6,"method":"shader.compile","params":{"sourcePath":"/no/such/file.slang"}})");
        DAEMON_CHECK(missing.find("-32002") != std::string::npos);
        const std::string unknown = server.handle_json(
            R"({"jsonrpc":"2.0","id":7,"method":"nope.method","params":{}})");
        DAEMON_CHECK(unknown.find("-32601") != std::string::npos);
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
