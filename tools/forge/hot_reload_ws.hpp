#pragma once

#include "moonlite/core/error.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace moonlite {
class MoonLiteEngine;
}

namespace moonlite::forge {

// Asset kinds pushed by `forge watch` (values mirror moonlite::AssetKind).
enum class HotReloadKind : uint8_t {
    Script = 0,   // .luau source compiled to bytecode by the server
    Scene = 1,    // .scene (MLSC v1/v2) bytes
    Material = 2, // .mat (MMAT) bytes
    Shader = 3,   // .slang compiled to WGSL by the server
};

// Binary WebSocket hot-reload frame.
//   v1 ("MLHR"): magic + u16 module_name_len + module_name + u32 len + Luau bytecode (scripts only)
//   v2 ("MLH2"): magic + u8 kind + u16 path_len + path + u32 len + payload
// v2 carries every asset kind; v1 frames still decode as Script packets.
struct HotReloadPacket {
    static constexpr uint32_t kMagic = 0x52484C4Du;   // "MLHR"
    static constexpr uint32_t kMagicV2 = 0x32484C4Du; // "MLH2"

    HotReloadKind kind{HotReloadKind::Script};
    std::string path;               // v2: project-relative asset path; v1: module name
    std::vector<std::byte> payload; // v2: asset bytes / WGSL text; v1: Luau bytecode

    // v1 field names kept as accessors for existing callers
    const std::string& module_name() const noexcept { return path; }
    const std::vector<std::byte>& bytecode() const noexcept { return payload; }

    std::vector<std::byte> encode() const noexcept;
    static Result<HotReloadPacket> decode(std::span<const std::byte> data) noexcept;
};

// Real RFC 6455 WebSocket Server watching a project directory for incremental hot-reload.
// Watches .luau (compiled to bytecode), .scene, .mat and .slang (compiled to WGSL with slangc).
class HotReloadWsServer {
public:
    HotReloadWsServer() noexcept = default;
    ~HotReloadWsServer() noexcept;

    HotReloadWsServer(const HotReloadWsServer&) = delete;
    HotReloadWsServer& operator=(const HotReloadWsServer&) = delete;

    VoidResult start(std::string watch_dir, uint16_t port = 0) noexcept;
    void stop() noexcept;

    // Poll directory once & push every modified asset as one binary frame
    uint32_t poll_once_and_broadcast() noexcept;

    // slangc used for .slang hot reload (defaults to $MOONLITE_SLANGC or "slangc" on PATH)
    void set_slangc(std::string path) noexcept { slangc_path_ = std::move(path); }
    const std::string& slangc() const noexcept { return slangc_path_; }

    uint16_t bound_port() const noexcept { return port_; }
    size_t client_count() const noexcept;
    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }

private:
    void accept_loop() noexcept;
    void accept_pending_clients() noexcept;
    void broadcast_binary(std::span<const std::byte> payload) noexcept;

    std::string watch_dir_;
    std::string slangc_path_{};
    int listen_fd_{-1};
    uint16_t port_{0};
    std::atomic<bool> running_{false};
    std::thread bg_thread_;
    mutable std::mutex clients_mutex_;
    std::vector<int> client_fds_;
    std::unordered_map<std::string, std::filesystem::file_time_type> mtimes_;
};

// Lightweight RFC 6455 WebSocket Client for MoonLite runtime / IDE preview hot-reload
class HotReloadWsClient {
public:
    HotReloadWsClient() noexcept = default;
    ~HotReloadWsClient() noexcept;

    VoidResult connect(std::string_view host, uint16_t port) noexcept;
    void disconnect() noexcept;

    // Non-blocking poll for incoming hot-reload frames
    Result<std::vector<HotReloadPacket>> poll_packets() noexcept;
    Result<uint32_t> poll_and_apply(MoonLiteEngine& engine) noexcept;

private:
    int sock_fd_{-1};
    std::vector<uint8_t> recv_buf_;
};

} // namespace moonlite::forge
