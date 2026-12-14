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

// Binary WebSocket hot-reload frame header: "MLHR" + module_name + Luau bytecode
struct HotReloadPacket {
    static constexpr uint32_t kMagic = 0x52484C4Du; // "MLHR"
    std::string module_name;
    std::vector<std::byte> bytecode;

    std::vector<std::byte> encode() const noexcept;
    static Result<HotReloadPacket> decode(std::span<const std::byte> data) noexcept;
};

// Real RFC 6455 WebSocket Server watching a Luau project directory for incremental hot-reload (< 50 ms)
class HotReloadWsServer {
public:
    HotReloadWsServer() noexcept = default;
    ~HotReloadWsServer() noexcept;

    HotReloadWsServer(const HotReloadWsServer&) = delete;
    HotReloadWsServer& operator=(const HotReloadWsServer&) = delete;

    VoidResult start(std::string watch_dir, uint16_t port = 0) noexcept;
    void stop() noexcept;

    // Poll directory once & push any modified .luau scripts as compiled bytecode frames
    uint32_t poll_once_and_broadcast() noexcept;

    uint16_t bound_port() const noexcept { return port_; }
    size_t client_count() const noexcept;
    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }

private:
    void accept_loop() noexcept;
    void accept_pending_clients() noexcept;
    void broadcast_binary(std::span<const std::byte> payload) noexcept;

    std::string watch_dir_;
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

    // Non-blocking poll for incoming MLHR bytecode frames
    Result<std::vector<HotReloadPacket>> poll_packets() noexcept;
    Result<uint32_t> poll_and_apply(MoonLiteEngine& engine) noexcept;

private:
    int sock_fd_{-1};
    std::vector<uint8_t> recv_buf_;
};

} // namespace moonlite::forge
