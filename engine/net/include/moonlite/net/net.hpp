#pragma once

#include "moonlite/core/math.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::net {

constexpr uint32_t kMaxPlayers = 16;
constexpr float kPlayerSpeed = 4.0f;

struct NetInput {
    uint32_t seq{0};
    float dt{1.0f / 60.0f};
    float move_x{0.0f};
    float move_y{0.0f};
    uint32_t buttons{0};
};

struct PlayerState {
    uint64_t peer_id{0};
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    uint32_t last_input_seq{0};
    int32_t score{0};
};

struct NetSnapshot {
    uint32_t tick{0};
    uint32_t server_time_ms{0};
    std::vector<PlayerState> players;
};

struct NetPacket {
    uint64_t from{0};
    std::vector<std::byte> data;
    bool reliable{true};
};

// Deterministic shared player integration used by both server authority and client prediction.
inline void integrate_player(PlayerState& player, const NetInput& input, float dt) noexcept {
    player.velocity = Vec3{input.move_x * kPlayerSpeed, 0.0f, input.move_y * kPlayerSpeed};
    player.position += player.velocity * dt;
    player.last_input_seq = input.seq;
    if (input.buttons & 1u) ++player.score;
}

class NetTransport {
public:
    virtual ~NetTransport() noexcept = default;
    virtual bool start_server(uint16_t port) noexcept = 0;
    virtual bool connect(std::string_view url) noexcept = 0;
    virtual void disconnect() noexcept = 0;
    virtual bool send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept = 0;
    virtual void poll(std::vector<NetPacket>& out) noexcept = 0;
    virtual bool is_connected() const noexcept = 0;
    virtual uint64_t local_peer_id() const noexcept = 0;
};

// In-process transport hub with optional simulated latency for deterministic 16-player tests.
class LoopbackNetwork {
public:
    explicit LoopbackNetwork(uint32_t latency_ms = 0, float drop_rate = 0.0f) noexcept;
    std::unique_ptr<NetTransport> create_endpoint(uint64_t peer_id, bool connected = true) noexcept;
    void set_latency_ms(uint32_t ms) noexcept;
    void set_drop_rate(float rate) noexcept;
    size_t queued_packets() const noexcept;

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

// Native LAN UDP transport (POSIX) / browser WebTransport datagram adapter via host JS bridge.
class UdpTransport final : public NetTransport {
public:
    explicit UdpTransport(bool server = false, uint64_t local_peer_id = 0) noexcept;
    ~UdpTransport() noexcept override;

    bool start_server(uint16_t port) noexcept override;
    bool connect(std::string_view url) noexcept override;
    void disconnect() noexcept override;
    bool send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept override;
    void poll(std::vector<NetPacket>& out) noexcept override;
    bool is_connected() const noexcept override;
    uint64_t local_peer_id() const noexcept override;
    uint16_t bound_port() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class WebTransportTransport final : public NetTransport {
public:
    WebTransportTransport() noexcept;
    ~WebTransportTransport() noexcept override;

    bool start_server(uint16_t port) noexcept override;
    bool connect(std::string_view url) noexcept override;
    void disconnect() noexcept override;
    bool send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept override;
    void poll(std::vector<NetPacket>& out) noexcept override;
    bool is_connected() const noexcept override;
    uint64_t local_peer_id() const noexcept override;

private:
    bool connected_{false};
    uint64_t local_id_{0};
};

// Reliable WebSocket transport: native POSIX RFC 6455 server/client and browser WebSocket client.
// Enables browser clients to join a native authoritative server without requiring QUIC/WebTransport.
class WebSocketTransport final : public NetTransport {
public:
    explicit WebSocketTransport(bool server = false, uint64_t local_peer_id = 0) noexcept;
    ~WebSocketTransport() noexcept override;

    bool start_server(uint16_t port) noexcept override;
    bool connect(std::string_view url) noexcept override;
    void disconnect() noexcept override;
    bool send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept override;
    void poll(std::vector<NetPacket>& out) noexcept override;
    bool is_connected() const noexcept override;
    uint64_t local_peer_id() const noexcept override;
    uint16_t bound_port() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Authoritative server: up to 16 peers, input application, snapshots each tick.
class NetServer {
public:
    explicit NetServer(NetTransport& transport, uint32_t max_players = kMaxPlayers) noexcept;
    bool start(uint16_t port = 0) noexcept;
    void stop() noexcept;
    void poll_inputs() noexcept;
    void tick(float dt) noexcept;
    void broadcast_snapshot() noexcept;

    uint32_t tick_index() const noexcept { return tick_; }
    uint32_t server_time_ms() const noexcept { return time_ms_; }
    const std::vector<PlayerState>& players() const noexcept { return players_; }
    size_t rejected_peers() const noexcept { return rejected_peers_; }
    bool is_running() const noexcept { return running_; }

private:
    bool find_player_index(uint64_t peer_id, size_t& out) const noexcept;
    void send_snapshot_to(uint64_t peer_id) noexcept;

    NetTransport& transport_;
    uint32_t max_players_{kMaxPlayers};
    bool running_{false};
    uint32_t tick_{0};
    uint32_t time_ms_{0};
    size_t rejected_peers_{0};
    std::vector<PlayerState> players_;
};

// Client: prediction + server reconciliation + snapshot interpolation buffer.
class NetClient {
public:
    explicit NetClient(NetTransport& transport) noexcept;

    bool connect(uint64_t server_peer_id = 0) noexcept;
    void disconnect() noexcept;
    bool send_input(NetInput input) noexcept;
    void poll() noexcept;
    void apply_snapshot(const NetSnapshot& snap) noexcept;

    bool is_connected() const noexcept { return connected_; }
    uint64_t local_peer_id() const noexcept { return local_peer_id_; }
    uint32_t next_input_seq() const noexcept { return next_input_seq_; }
    uint32_t last_ack_seq() const noexcept { return last_ack_seq_; }
    uint32_t last_snapshot_tick() const noexcept { return last_snapshot_tick_; }
    size_t pending_input_count() const noexcept { return pending_inputs_.size(); }
    size_t snapshots_buffered() const noexcept { return snapshots_.size(); }
    const PlayerState& predicted_local() const noexcept { return predicted_; }
    const NetSnapshot* latest_snapshot() const noexcept;

    // Interpolates a remote player's position at (now_ms - render_delay_ms) from snapshot history.
    bool sample_remote(uint64_t peer_id, uint32_t now_ms, uint32_t render_delay_ms,
                       Vec3& out_position) const noexcept;

private:
    static constexpr size_t kMaxPendingInputs = 128;
    static constexpr size_t kMaxSnapshots = 64;

    NetTransport& transport_;
    bool connected_{false};
    uint64_t local_peer_id_{0};
    uint64_t server_peer_id_{0};
    uint32_t next_input_seq_{0};
    uint32_t last_ack_seq_{0};
    uint32_t last_snapshot_tick_{0};
    PlayerState predicted_{};
    std::deque<NetInput> pending_inputs_;
    std::deque<NetSnapshot> snapshots_;
};

} // namespace moonlite::net
