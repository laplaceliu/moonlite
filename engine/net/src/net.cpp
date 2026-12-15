#include "moonlite/net/net.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

#include <array>
#include <random>

namespace moonlite::net {

#if defined(__EMSCRIPTEN__)
EM_JS(int, ml_wt_connect, (const char* url), {
    if (typeof window === 'undefined' || typeof WebTransport === 'undefined') return 0;
    try {
        const wt = new WebTransport(UTF8ToString(url));
        const st = { wt: wt, writer: null, rx: [], ready: false, closed: false };
        window.__mlWebTransport = st;
        wt.ready.then(() => {
            st.ready = true;
            st.writer = wt.datagrams.writable.getWriter();
        }).catch(() => { st.closed = true; });
        wt.closed.then(() => { st.closed = true; }).catch(() => { st.closed = true; });
        const readerPromise = wt.datagrams.readable.getReader();
        readerPromise.then((reader) => {
            const pump = () => reader.read().then((r) => {
                if (r.done) return;
                if (r.value && st.rx.length < 256) st.rx.push(new Uint8Array(r.value));
                pump();
            }).catch(() => {});
            pump();
        }).catch(() => {});
        return 1;
    } catch (e) {
        return 0;
    }
});
EM_JS(int, ml_wt_connected, (), {
    const st = window.__mlWebTransport;
    return (st && !st.closed) ? 1 : 0;
});
EM_JS(int, ml_wt_send, (int ptr, int len), {
    const st = window.__mlWebTransport;
    if (!st || !st.ready || !st.writer || st.closed) return 0;
    try {
        const arr = new Uint8Array(len);
        for (let i = 0; i < len; ++i) arr[i] = HEAPU8[ptr + i];
        st.writer.write(arr).catch(() => {});
        return 1;
    } catch (e) {
        return 0;
    }
});
EM_JS(int, ml_wt_recv, (int ptr, int cap), {
    const st = window.__mlWebTransport;
    if (!st || !st.rx || !st.rx.length) return -1;
    const arr = st.rx.shift();
    const len = Math.min(arr.length, cap);
    HEAPU8.set(arr.subarray(0, len), ptr);
    return len;
});
EM_JS(void, ml_wt_close, (), {
    const st = window.__mlWebTransport;
    if (st) {
        try { if (st.wt) st.wt.close(); } catch (e) {}
        st.closed = true;
        window.__mlWebTransport = null;
    }
});
EM_JS(int, ml_ws_connect, (const char* url), {
    if (typeof WebSocket === 'undefined') return 0;
    try {
        const ws = new WebSocket(UTF8ToString(url));
        ws.binaryType = 'arraybuffer';
        const st = { ws: ws, open: false, closed: false, q: [] };
        window.__mlWsNet = st;
        ws.onopen = () => { st.open = true; };
        ws.onclose = () => { st.closed = true; };
        ws.onerror = () => { st.closed = true; };
        ws.onmessage = (e) => {
            if (e.data instanceof ArrayBuffer && st.q.length < 512) st.q.push(new Uint8Array(e.data));
        };
        return 1;
    } catch (e) {
        return 0;
    }
});
EM_JS(int, ml_ws_open, (), {
    const st = window.__mlWsNet;
    return (st && st.open && !st.closed) ? 1 : 0;
});
EM_JS(int, ml_ws_send, (int ptr, int len), {
    const st = window.__mlWsNet;
    if (!st || !st.open || st.closed || st.ws.readyState !== 1) return 0;
    try {
        const arr = new Uint8Array(len);
        for (let i = 0; i < len; ++i) arr[i] = HEAPU8[ptr + i];
        st.ws.send(arr);
        return 1;
    } catch (e) {
        return 0;
    }
});
EM_JS(int, ml_ws_recv, (int ptr, int cap), {
    const st = window.__mlWsNet;
    if (!st || !st.q || st.q.length === 0) return -1;
    const arr = st.q.shift();
    const n = Math.min(arr.length, cap);
    HEAPU8.set(arr.subarray(0, n), ptr);
    return n;
});
EM_JS(void, ml_ws_close, (), {
    const st = window.__mlWsNet;
    if (st) {
        try { if (st.ws) st.ws.close(); } catch (e) {}
        st.closed = true;
        window.__mlWsNet = null;
    }
});
#endif

namespace {

constexpr uint32_t kWireMagic = 0x4D4C4E54u; // "MLNT"
constexpr uint16_t kWireVersion = 1;

enum class WireType : uint16_t {
    Hello = 1,
    Welcome = 2,
    Input = 3,
    Snapshot = 4,
    Disconnect = 5,
};

struct WireHeader {
    uint32_t magic{kWireMagic};
    uint16_t version{kWireVersion};
    uint16_t type{0};
    uint64_t from_peer{0};
    uint32_t payload_count{0};
};

struct WirePlayer {
    uint64_t peer_id{0};
    float px{0}, py{0}, pz{0};
    float vx{0}, vy{0}, vz{0};
    uint32_t last_input_seq{0};
    int32_t score{0};
};

struct WireInput {
    uint32_t seq{0};
    float dt{1.0f / 60.0f};
    float move_x{0}, move_y{0};
    uint32_t buttons{0};
};

struct WireSnapshotHeader {
    uint32_t tick{0};
    uint32_t server_time_ms{0};
};

struct WireWelcome {
    uint64_t assigned_peer{0};
};

template <typename T>
void append_pod(std::vector<std::byte>& out, const T& v) {
    const size_t off = out.size();
    out.resize(off + sizeof(T));
    std::memcpy(out.data() + off, &v, sizeof(T));
}

template <typename T>
bool read_pod(std::span<const std::byte> data, size_t& pos, T& out) noexcept {
    if (pos + sizeof(T) > data.size()) return false;
    std::memcpy(&out, data.data() + pos, sizeof(T));
    pos += sizeof(T);
    return true;
}

std::vector<std::byte> make_packet(WireType type, uint64_t from, const void* payload, size_t payload_size,
                                   uint32_t count) {
    std::vector<std::byte> out(sizeof(WireHeader) + payload_size);
    WireHeader hdr{};
    hdr.type = static_cast<uint16_t>(type);
    hdr.from_peer = from;
    hdr.payload_count = count;
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    if (payload_size > 0) std::memcpy(out.data() + sizeof(hdr), payload, payload_size);
    return out;
}

bool decode_header(std::span<const std::byte> data, size_t& pos, WireHeader& out) noexcept {
    if (!read_pod(data, pos, out)) return false;
    return out.magic == kWireMagic && out.version == kWireVersion;
}

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
inline uint32_t ws_rotl32(uint32_t v, int n) noexcept { return (v << n) | (v >> (32 - n)); }

std::array<uint8_t, 20> ws_sha1(std::string_view msg) noexcept {
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    std::vector<uint8_t> buf(msg.begin(), msg.end());
    const uint64_t bit_len = static_cast<uint64_t>(buf.size()) * 8ULL;
    buf.push_back(0x80u);
    while ((buf.size() % 64) != 56) buf.push_back(0);
    for (int i = 7; i >= 0; --i) buf.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFF));
    for (size_t off = 0; off < buf.size(); off += 64) {
        uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(buf[off + i * 4]) << 24) | (uint32_t(buf[off + i * 4 + 1]) << 16) |
                   (uint32_t(buf[off + i * 4 + 2]) << 8) | uint32_t(buf[off + i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) w[i] = ws_rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const uint32_t temp = ws_rotl32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = ws_rotl32(b, 30); b = a; a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    std::array<uint8_t, 20> out{};
    const uint32_t hs[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>(hs[i] >> 24);
        out[i * 4 + 1] = static_cast<uint8_t>(hs[i] >> 16);
        out[i * 4 + 2] = static_cast<uint8_t>(hs[i] >> 8);
        out[i * 4 + 3] = static_cast<uint8_t>(hs[i]);
    }
    return out;
}

std::string ws_base64(const uint8_t* data, size_t len) noexcept {
    static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(triple >> 18) & 0x3F]);
        out.push_back(kTbl[(triple >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kTbl[(triple >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kTbl[triple & 0x3F] : '=');
    }
    return out;
}

std::string ws_accept_key(std::string_view client_key) {
    std::string combined(client_key);
    combined += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto digest = ws_sha1(combined);
    return ws_base64(digest.data(), digest.size());
}

bool ws_send_all(int fd, const void* data, size_t len) noexcept {
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, ptr + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::vector<uint8_t> ws_build_frame(std::span<const std::byte> payload, bool mask_client) noexcept {
    std::vector<uint8_t> frame;
    frame.reserve(payload.size() + 14);
    frame.push_back(0x82u);
    const uint8_t mask_bit = mask_client ? 0x80u : 0x00u;
    if (payload.size() < 126) {
        frame.push_back(mask_bit | static_cast<uint8_t>(payload.size()));
    } else if (payload.size() <= 65535) {
        frame.push_back(mask_bit | 126u);
        frame.push_back(static_cast<uint8_t>((payload.size() >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(payload.size() & 0xFF));
    } else {
        frame.push_back(mask_bit | 127u);
        const uint64_t sz = payload.size();
        for (int i = 7; i >= 0; --i) frame.push_back(static_cast<uint8_t>((sz >> (i * 8)) & 0xFF));
    }
    if (mask_client) {
        thread_local std::mt19937 rng{std::random_device{}()};
        const uint32_t r = rng();
        const uint8_t mkey[4]{static_cast<uint8_t>(r & 0xFF), static_cast<uint8_t>((r >> 8) & 0xFF),
                              static_cast<uint8_t>((r >> 16) & 0xFF), static_cast<uint8_t>((r >> 24) & 0xFF)};
        frame.insert(frame.end(), mkey, mkey + 4);
        for (size_t i = 0; i < payload.size(); ++i) {
            frame.push_back(static_cast<uint8_t>(payload[i]) ^ mkey[i & 3]);
        }
    } else {
        const auto* b = reinterpret_cast<const uint8_t*>(payload.data());
        frame.insert(frame.end(), b, b + payload.size());
    }
    return frame;
}

void ws_parse_frames(std::vector<uint8_t>& buf, std::vector<std::vector<std::byte>>& out) noexcept {
    size_t pos = 0;
    while (buf.size() - pos >= 2) {
        const uint8_t opcode = buf[pos] & 0x0Fu;
        const uint8_t b1 = buf[pos + 1];
        const bool masked = (b1 & 0x80u) != 0;
        uint64_t plen = (b1 & 0x7Fu);
        size_t hdr = 2;
        if (plen == 126) {
            if (buf.size() - pos < 4) break;
            plen = (uint64_t(buf[pos + 2]) << 8) | buf[pos + 3];
            hdr = 4;
        } else if (plen == 127) {
            if (buf.size() - pos < 10) break;
            plen = 0;
            for (int i = 0; i < 8; ++i) plen = (plen << 8) | buf[pos + 2 + i];
            hdr = 10;
        }
        const size_t mask_len = masked ? 4 : 0;
        if (buf.size() - pos < hdr + mask_len + plen) break;
        if (opcode == 2 || opcode == 1) {
            const uint8_t* payload = buf.data() + pos + hdr + mask_len;
            const uint8_t* mask = masked ? buf.data() + pos + hdr : nullptr;
            std::vector<std::byte> msg(static_cast<size_t>(plen));
            for (size_t i = 0; i < static_cast<size_t>(plen); ++i) {
                const uint8_t v = mask ? (payload[i] ^ mask[i & 3]) : payload[i];
                msg[i] = static_cast<std::byte>(v);
            }
            out.push_back(std::move(msg));
        }
        pos += hdr + mask_len + static_cast<size_t>(plen);
        if (opcode == 8) break;
    }
    if (pos > 0) buf.erase(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(pos));
}
#endif

} // namespace

// ---------------- LoopbackNetwork ----------------

struct LoopbackNetwork::Shared {
    struct Queued {
        uint64_t to{0};
        uint64_t from{0};
        std::chrono::steady_clock::time_point due{};
        std::vector<std::byte> data;
        bool reliable{true};
    };
    uint32_t latency_ms{0};
    float drop_rate{0.0f};
    uint32_t rng{0x1234567u};
    std::vector<Queued> queue;

    uint32_t next_rand() noexcept {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return rng;
    }
};

LoopbackNetwork::LoopbackNetwork(uint32_t latency_ms, float drop_rate) noexcept
    : shared_(std::make_shared<Shared>()) {
    shared_->latency_ms = latency_ms;
    shared_->drop_rate = drop_rate;
}

void LoopbackNetwork::set_latency_ms(uint32_t ms) noexcept {
    shared_->latency_ms = ms;
}

void LoopbackNetwork::set_drop_rate(float rate) noexcept {
    shared_->drop_rate = std::clamp(rate, 0.0f, 1.0f);
}

size_t LoopbackNetwork::queued_packets() const noexcept {
    return shared_->queue.size();
}

std::unique_ptr<NetTransport> LoopbackNetwork::create_endpoint(uint64_t peer_id, bool connected) noexcept {
    class Endpoint final : public NetTransport {
    public:
        Endpoint(std::shared_ptr<Shared> shared, uint64_t id, bool conn) noexcept
            : shared_(std::move(shared)), id_(id), connected_(conn) {}

        bool start_server(uint16_t /*port*/) noexcept override {
            connected_ = true;
            return true;
        }
        bool connect(std::string_view /*url*/) noexcept override {
            connected_ = true;
            return true;
        }
        void disconnect() noexcept override { connected_ = false; }
        bool send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept override {
            if (!connected_) return false;
            if (shared_->drop_rate > 0.0f) {
                const float r = static_cast<float>(shared_->next_rand() & 0xFFFFu) / 65535.0f;
                if (r < shared_->drop_rate) return true; // simulated loss
            }
            Shared::Queued q{};
            q.to = peer_id;
            q.from = id_;
            q.due = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(shared_->latency_ms);
            q.data.assign(data.begin(), data.end());
            q.reliable = reliable;
            shared_->queue.push_back(std::move(q));
            return true;
        }
        void poll(std::vector<NetPacket>& out) noexcept override {
            if (!connected_) return;
            const auto now = std::chrono::steady_clock::now();
            for (size_t i = 0; i < shared_->queue.size();) {
                auto& q = shared_->queue[i];
                if (q.to == id_ && q.due <= now) {
                    out.push_back(NetPacket{q.from, std::move(q.data), q.reliable});
                    shared_->queue.erase(shared_->queue.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    ++i;
                }
            }
        }
        bool is_connected() const noexcept override { return connected_; }
        uint64_t local_peer_id() const noexcept override { return id_; }

    private:
        std::shared_ptr<Shared> shared_;
        uint64_t id_{0};
        bool connected_{false};
    };
    return std::make_unique<Endpoint>(shared_, peer_id, connected);
}

// ---------------- UdpTransport (native POSIX LAN / stub elsewhere) ----------------

struct UdpTransport::Impl {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    int fd{-1};
    bool server{false};
    bool connected{false};
    uint64_t local_id{0};
    uint32_t next_peer_id{1};
    uint16_t bound_port{0};
    sockaddr_in server_addr{};
    sockaddr_in peer_addrs[kMaxPlayers]{};
    uint64_t peer_ids[kMaxPlayers]{};
    bool peer_used[kMaxPlayers]{};
#else
    bool server{false};
    bool connected{false};
    uint64_t local_id{0};
    uint32_t next_peer_id{1};
    uint16_t bound_port{0};
#endif
};

UdpTransport::UdpTransport(bool server, uint64_t local_peer_id) noexcept : impl_(std::make_unique<Impl>()) {
    impl_->server = server;
    impl_->local_id = local_peer_id;
}

UdpTransport::~UdpTransport() noexcept {
    disconnect();
}

bool UdpTransport::start_server(uint16_t port) noexcept {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    if (impl_->fd >= 0) return true;
    impl_->fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (impl_->fd < 0) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (::bind(impl_->fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(impl_->fd);
        impl_->fd = -1;
        return false;
    }
    const int flags = ::fcntl(impl_->fd, F_GETFL, 0);
    ::fcntl(impl_->fd, F_SETFL, flags | O_NONBLOCK);
    sockaddr_in actual{};
    socklen_t alen = sizeof(actual);
    if (::getsockname(impl_->fd, reinterpret_cast<sockaddr*>(&actual), &alen) == 0) {
        impl_->bound_port = ntohs(actual.sin_port);
    }
    impl_->connected = true;
    return true;
#else
    (void)port;
    return false;
#endif
}

bool UdpTransport::connect(std::string_view url) noexcept {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    if (impl_->fd >= 0) return true;
    // Expected form: "udp://host:port" or "host:port".
    if (url.rfind("udp://", 0) == 0) url.remove_prefix(6);
    const size_t colon = url.find_last_of(':');
    if (colon == std::string_view::npos) return false;
    const std::string host(url.substr(0, colon));
    const uint16_t port = static_cast<uint16_t>(std::strtoul(std::string(url.substr(colon + 1)).c_str(), nullptr, 10));
    impl_->fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (impl_->fd < 0) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        ::close(impl_->fd);
        impl_->fd = -1;
        return false;
    }
    const int flags = ::fcntl(impl_->fd, F_GETFL, 0);
    ::fcntl(impl_->fd, F_SETFL, flags | O_NONBLOCK);
    impl_->server_addr = addr;
    impl_->connected = true;
    return true;
#else
    (void)url;
    return false;
#endif
}

void UdpTransport::disconnect() noexcept {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    if (impl_->fd >= 0) {
        ::close(impl_->fd);
        impl_->fd = -1;
    }
    std::memset(impl_->peer_addrs, 0, sizeof(impl_->peer_addrs));
    std::memset(impl_->peer_used, 0, sizeof(impl_->peer_used));
    impl_->next_peer_id = 1;
#endif
    impl_->connected = false;
}

bool UdpTransport::send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept {
    (void)reliable;
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    if (!impl_->connected || impl_->fd < 0) return false;
    sockaddr_in target{};
    if (impl_->server) {
        bool found = false;
        for (uint32_t i = 0; i < kMaxPlayers; ++i) {
            if (impl_->peer_used[i] && impl_->peer_ids[i] == peer_id) {
                target = impl_->peer_addrs[i];
                found = true;
                break;
            }
        }
        if (!found) return false;
    } else {
        target = impl_->server_addr;
    }
    const ssize_t sent = ::sendto(impl_->fd, data.data(), data.size(), 0,
                                  reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    return sent == static_cast<ssize_t>(data.size());
#else
    (void)peer_id; (void)data;
    return false;
#endif
}

void UdpTransport::poll(std::vector<NetPacket>& out) noexcept {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    if (!impl_->connected || impl_->fd < 0) return;
    for (;;) {
        std::byte buf[2048];
        sockaddr_in src{};
        socklen_t slen = sizeof(src);
        const ssize_t n = ::recvfrom(impl_->fd, buf, sizeof(buf), 0,
                                     reinterpret_cast<sockaddr*>(&src), &slen);
        if (n <= 0) break;
        uint64_t from_peer = 0;
        if (impl_->server) {
            bool found = false;
            for (uint32_t i = 0; i < kMaxPlayers; ++i) {
                if (impl_->peer_used[i] && impl_->peer_addrs[i].sin_addr.s_addr == src.sin_addr.s_addr &&
                    impl_->peer_addrs[i].sin_port == src.sin_port) {
                    from_peer = impl_->peer_ids[i];
                    found = true;
                    break;
                }
            }
            if (!found && impl_->next_peer_id <= kMaxPlayers) {
                const uint32_t slot = impl_->next_peer_id - 1;
                impl_->peer_used[slot] = true;
                impl_->peer_ids[slot] = impl_->next_peer_id++;
                impl_->peer_addrs[slot] = src;
                from_peer = impl_->peer_ids[slot];
            }
        } else {
            from_peer = 0; // server peer
        }
        NetPacket pkt{};
        pkt.from = from_peer;
        pkt.data.assign(buf, buf + static_cast<size_t>(n));
        out.push_back(std::move(pkt));
    }
#else
    (void)out;
#endif
}

bool UdpTransport::is_connected() const noexcept {
    return impl_->connected;
}

uint64_t UdpTransport::local_peer_id() const noexcept {
    return impl_->local_id;
}

uint16_t UdpTransport::bound_port() const noexcept {
    return impl_->bound_port;
}

// ---------------- WebTransportTransport (browser datagrams via host bridge) ----------------

WebTransportTransport::WebTransportTransport() noexcept = default;
WebTransportTransport::~WebTransportTransport() noexcept { disconnect(); }

bool WebTransportTransport::start_server(uint16_t /*port*/) noexcept { return false; }

bool WebTransportTransport::connect(std::string_view url) noexcept {
#if defined(__EMSCRIPTEN__)
    if (url.empty()) return false;
    const std::string u(url);
    connected_ = ml_wt_connect(u.c_str()) != 0;
    return connected_;
#else
    (void)url;
    return false;
#endif
}

void WebTransportTransport::disconnect() noexcept {
#if defined(__EMSCRIPTEN__)
    if (connected_) ml_wt_close();
#endif
    connected_ = false;
}

bool WebTransportTransport::send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept {
    (void)peer_id;
    (void)reliable;
#if defined(__EMSCRIPTEN__)
    if (!connected_ || data.empty()) return false;
    return ml_wt_send(reinterpret_cast<int>(data.data()),
                      static_cast<int>(data.size())) != 0;
#else
    (void)data;
    return false;
#endif
}

void WebTransportTransport::poll(std::vector<NetPacket>& out) noexcept {
#if defined(__EMSCRIPTEN__)
    if (!connected_) return;
    if (ml_wt_connected() == 0) {
        connected_ = false;
        return;
    }
    for (;;) {
        std::byte buf[2048];
        const int n = ml_wt_recv(reinterpret_cast<int>(buf), static_cast<int>(sizeof(buf)));
        if (n < 0) break;
        NetPacket pkt{};
        pkt.from = 0;
        pkt.data.assign(buf, buf + n);
        out.push_back(std::move(pkt));
    }
#else
    (void)out;
#endif
}

bool WebTransportTransport::is_connected() const noexcept { return connected_; }
uint64_t WebTransportTransport::local_peer_id() const noexcept { return local_id_; }

// ---------------- NetServer ----------------

NetServer::NetServer(NetTransport& transport, uint32_t max_players) noexcept
    : transport_(transport), max_players_(std::min<uint32_t>(max_players, kMaxPlayers)) {}

bool NetServer::start(uint16_t port) noexcept {
    if (!transport_.start_server(port)) return false;
    running_ = true;
    tick_ = 0;
    time_ms_ = 0;
    rejected_peers_ = 0;
    players_.clear();
    return true;
}

void NetServer::stop() noexcept {
    running_ = false;
    transport_.disconnect();
}

bool NetServer::find_player_index(uint64_t peer_id, size_t& out) const noexcept {
    for (size_t i = 0; i < players_.size(); ++i) {
        if (players_[i].peer_id == peer_id) {
            out = i;
            return true;
        }
    }
    return false;
}

void NetServer::poll_inputs() noexcept {
    std::vector<NetPacket> packets;
    transport_.poll(packets);
    for (const auto& pkt : packets) {
        size_t pos = 0;
        WireHeader hdr{};
        if (!decode_header(pkt.data, pos, hdr)) continue;
        const uint64_t peer = pkt.from != 0 ? pkt.from : hdr.from_peer;
        if (peer == 0) continue;
        if (hdr.type == static_cast<uint16_t>(WireType::Hello)) {
            size_t idx = 0;
            if (!find_player_index(peer, idx)) {
                if (players_.size() >= max_players_) {
                    ++rejected_peers_;
                    continue;
                }
                PlayerState ps{};
                ps.peer_id = peer;
                players_.push_back(ps);
            }
            WireWelcome welcome{};
            welcome.assigned_peer = peer;
            const auto reply = make_packet(WireType::Welcome, 0, &welcome, sizeof(welcome), 1);
            (void)transport_.send(peer, reply, true);
        } else if (hdr.type == static_cast<uint16_t>(WireType::Input)) {
            size_t idx = 0;
            if (find_player_index(peer, idx)) {
                WireInput wi{};
                if (read_pod(pkt.data, pos, wi)) {
                    NetInput in{wi.seq, std::clamp(wi.dt, 0.0f, 0.1f), wi.move_x, wi.move_y, wi.buttons};
                    PlayerState& ps = players_[idx];
                    if (in.seq > ps.last_input_seq) integrate_player(ps, in, in.dt);
                }
            }
        } else if (hdr.type == static_cast<uint16_t>(WireType::Disconnect)) {
            size_t idx = 0;
            if (find_player_index(peer, idx)) {
                players_.erase(players_.begin() + static_cast<ptrdiff_t>(idx));
            }
        }
    }
}

void NetServer::send_snapshot_to(uint64_t peer_id) noexcept {
    std::vector<WirePlayer> wire(players_.size());
    for (size_t i = 0; i < players_.size(); ++i) {
        const PlayerState& p = players_[i];
        WirePlayer& w = wire[i];
        w.peer_id = p.peer_id;
        w.px = p.position.x; w.py = p.position.y; w.pz = p.position.z;
        w.vx = p.velocity.x; w.vy = p.velocity.y; w.vz = p.velocity.z;
        w.last_input_seq = p.last_input_seq;
        w.score = p.score;
    }
    const size_t header_size = sizeof(WireHeader) + sizeof(WireSnapshotHeader);
    const size_t body_size = wire.size() * sizeof(WirePlayer);
    std::vector<std::byte> payload(header_size + body_size);
    WireHeader hdr{};
    hdr.type = static_cast<uint16_t>(WireType::Snapshot);
    hdr.payload_count = static_cast<uint32_t>(wire.size());
    WireSnapshotHeader sh{tick_, time_ms_};
    std::memcpy(payload.data(), &hdr, sizeof(hdr));
    std::memcpy(payload.data() + sizeof(hdr), &sh, sizeof(sh));
    if (body_size > 0) {
        std::memcpy(payload.data() + header_size, wire.data(), body_size);
    }
    (void)transport_.send(peer_id, payload, false);
}

void NetServer::broadcast_snapshot() noexcept {
    for (const auto& p : players_) send_snapshot_to(p.peer_id);
}

void NetServer::tick(float dt) noexcept {
    if (!running_) return;
    poll_inputs();
    ++tick_;
    const float ms = std::max(0.0f, dt) * 1000.0f;
    time_ms_ += static_cast<uint32_t>(ms + 0.5f);
    broadcast_snapshot();
}

// ---------------- NetClient ----------------

NetClient::NetClient(NetTransport& transport) noexcept : transport_(transport) {}

bool NetClient::connect(uint64_t server_peer_id) noexcept {
    if (!transport_.is_connected() && !transport_.connect("loopback://")) {
        // Transport may already be connected (Loopback endpoint); connect() returning false
        // still allows already-connected transports to proceed.
    }
    if (!transport_.is_connected()) return false;
    local_peer_id_ = transport_.local_peer_id();
    server_peer_id_ = server_peer_id;
    connected_ = true;
    const auto hello = make_packet(WireType::Hello, local_peer_id_, nullptr, 0, 0);
    (void)transport_.send(server_peer_id_, hello, true);
    return true;
}

void NetClient::disconnect() noexcept {
    if (connected_) {
        const auto bye = make_packet(WireType::Disconnect, local_peer_id_, nullptr, 0, 0);
        (void)transport_.send(server_peer_id_, bye, true);
    }
    connected_ = false;
}

bool NetClient::send_input(NetInput input) noexcept {
    if (!connected_) return false;
    if (input.seq == 0) input.seq = ++next_input_seq_;
    else next_input_seq_ = std::max(next_input_seq_, input.seq);
    input.dt = std::clamp(input.dt, 0.0f, 0.1f);

    if (predicted_.peer_id == 0) predicted_.peer_id = local_peer_id_;
    integrate_player(predicted_, input, input.dt);
    pending_inputs_.push_back(input);
    if (pending_inputs_.size() > kMaxPendingInputs) pending_inputs_.pop_front();

    WireInput wi{input.seq, input.dt, input.move_x, input.move_y, input.buttons};
    const auto pkt = make_packet(WireType::Input, local_peer_id_, &wi, sizeof(wi), 1);
    (void)transport_.send(server_peer_id_, pkt, true);
    return true;
}

void NetClient::apply_snapshot(const NetSnapshot& snap) noexcept {
    if (snapshots_.size() >= kMaxSnapshots) snapshots_.pop_front();
    snapshots_.push_back(snap);
    last_snapshot_tick_ = snap.tick;

    for (const auto& p : snap.players) {
        if (p.peer_id != local_peer_id_) continue;
        last_ack_seq_ = p.last_input_seq;
        while (!pending_inputs_.empty() && pending_inputs_.front().seq <= last_ack_seq_) {
            pending_inputs_.pop_front();
        }
        predicted_ = p;
        predicted_.peer_id = local_peer_id_;
        for (const auto& in : pending_inputs_) {
            integrate_player(predicted_, in, in.dt);
        }
        break;
    }
}

void NetClient::poll() noexcept {
    if (!connected_) return;
    std::vector<NetPacket> packets;
    transport_.poll(packets);
    for (const auto& pkt : packets) {
        size_t pos = 0;
        WireHeader hdr{};
        if (!decode_header(pkt.data, pos, hdr)) continue;
        if (hdr.type == static_cast<uint16_t>(WireType::Welcome)) {
            WireWelcome w{};
            if (read_pod(pkt.data, pos, w)) {
                if (local_peer_id_ == 0) local_peer_id_ = w.assigned_peer;
            }
        } else if (hdr.type == static_cast<uint16_t>(WireType::Snapshot)) {
            WireSnapshotHeader sh{};
            if (!read_pod(pkt.data, pos, sh)) continue;
            NetSnapshot snap{};
            snap.tick = sh.tick;
            snap.server_time_ms = sh.server_time_ms;
            snap.players.reserve(hdr.payload_count);
            for (uint32_t i = 0; i < hdr.payload_count; ++i) {
                WirePlayer wp{};
                if (!read_pod(pkt.data, pos, wp)) break;
                PlayerState ps{};
                ps.peer_id = wp.peer_id;
                ps.position = {wp.px, wp.py, wp.pz};
                ps.velocity = {wp.vx, wp.vy, wp.vz};
                ps.last_input_seq = wp.last_input_seq;
                ps.score = wp.score;
                snap.players.push_back(ps);
            }
            apply_snapshot(snap);
        }
    }
}

const NetSnapshot* NetClient::latest_snapshot() const noexcept {
    return snapshots_.empty() ? nullptr : &snapshots_.back();
}

bool NetClient::sample_remote(uint64_t peer_id, uint32_t now_ms, uint32_t render_delay_ms,
                              Vec3& out_position) const noexcept {
    if (snapshots_.empty()) return false;
    const uint32_t sample_time = now_ms > render_delay_ms ? now_ms - render_delay_ms : 0;
    const auto find_player = [peer_id](const NetSnapshot& s, Vec3& pos) noexcept -> bool {
        for (const auto& p : s.players) {
            if (p.peer_id == peer_id) {
                pos = p.position;
                return true;
            }
        }
        return false;
    };
    if (sample_time <= snapshots_.front().server_time_ms) {
        return find_player(snapshots_.front(), out_position);
    }
    if (sample_time >= snapshots_.back().server_time_ms) {
        return find_player(snapshots_.back(), out_position);
    }
    for (size_t i = 1; i < snapshots_.size(); ++i) {
        const NetSnapshot& a = snapshots_[i - 1];
        const NetSnapshot& b = snapshots_[i];
        if (sample_time < a.server_time_ms || sample_time > b.server_time_ms) continue;
        Vec3 pa{}, pb{};
        if (!find_player(a, pa) || !find_player(b, pb)) continue;
        const uint32_t span = b.server_time_ms > a.server_time_ms
                                  ? b.server_time_ms - a.server_time_ms : 1u;
        const float alpha = static_cast<float>(sample_time - a.server_time_ms) /
                            static_cast<float>(span);
        out_position = pa + (pb - pa) * alpha;
        return true;
    }
    // Fallback: nearest snapshot containing the requested peer.
    for (const auto& snap : snapshots_) {
        Vec3 pos{};
        if (find_player(snap, pos) && snap.server_time_ms >= sample_time) {
            out_position = pos;
            return true;
        }
    }
    return find_player(snapshots_.back(), out_position);
}

// ---------------- WebSocketTransport (native RFC 6455 server/client + browser client) ----------------

struct WebSocketTransport::Impl {
    bool server{false};
    uint64_t local_id{0};
    bool connected{false};
    uint16_t bound_port{0};
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    int listen_fd{-1};
    struct ServerConn {
        int fd{-1};
        uint64_t peer_id{0};
        std::vector<uint8_t> recv_buf;
    };
    std::vector<ServerConn> conns;
    uint64_t next_peer_id{1};
    int client_fd{-1};
    std::vector<uint8_t> client_recv_buf;
#endif
};

WebSocketTransport::WebSocketTransport(bool server, uint64_t local_peer_id) noexcept
    : impl_(std::make_unique<Impl>()) {
    impl_->server = server;
    impl_->local_id = local_peer_id;
}

WebSocketTransport::~WebSocketTransport() noexcept {
    disconnect();
}

bool WebSocketTransport::start_server(uint16_t port) noexcept {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    if (impl_->listen_fd >= 0) return true;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return false;
    }
    sockaddr_in actual{};
    socklen_t alen = sizeof(actual);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&actual), &alen) == 0) {
        impl_->bound_port = ntohs(actual.sin_port);
    }
    if (::listen(fd, 16) != 0) {
        ::close(fd);
        return false;
    }
    const int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    impl_->listen_fd = fd;
    impl_->connected = true;
    return true;
#else
    (void)port;
    return false;
#endif
}

bool WebSocketTransport::connect(std::string_view url) noexcept {
    disconnect();
#if defined(__EMSCRIPTEN__)
    if (url.rfind("ws://", 0) != 0 && url.rfind("wss://", 0) != 0) return false;
    const std::string u(url);
    impl_->connected = ml_ws_connect(u.c_str()) != 0;
    return impl_->connected;
#elif !defined(_WIN32)
    if (url.rfind("ws://", 0) != 0) return false; // native wss:// requires TLS proxy
    url.remove_prefix(5);
    const size_t slash = url.find('/');
    const std::string_view hostport = (slash == std::string_view::npos) ? url : url.substr(0, slash);
    const std::string path = (slash == std::string_view::npos) ? "/" : std::string(url.substr(slash));
    std::string host(hostport);
    std::string port = "80";
    if (const size_t colon = hostport.rfind(':'); colon != std::string_view::npos) {
        host = std::string(hostport.substr(0, colon));
        port = std::string(hostport.substr(colon + 1));
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) return false;
    int fd = -1;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(res);
    if (fd < 0) return false;
    timeval tv{2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    const std::string req =
        "GET " + path + " HTTP/1.1\r\n"
        "Host: " + std::string(hostport) + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    if (!ws_send_all(fd, req.data(), req.size())) {
        ::close(fd);
        return false;
    }
    std::string resp;
    char buf[1024];
    while (resp.find("\r\n\r\n") == std::string::npos) {
        const ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
        if (r <= 0) break;
        resp.append(buf, static_cast<size_t>(r));
    }
    if (resp.find("101") == std::string::npos) {
        ::close(fd);
        return false;
    }
    const int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    impl_->client_fd = fd;
    impl_->connected = true;
    return true;
#else
    (void)url;
    return false;
#endif
}

void WebSocketTransport::disconnect() noexcept {
#if defined(__EMSCRIPTEN__)
    if (impl_->connected) ml_ws_close();
#elif !defined(_WIN32)
    if (impl_->listen_fd >= 0) {
        ::close(impl_->listen_fd);
        impl_->listen_fd = -1;
    }
    for (auto& c : impl_->conns) {
        if (c.fd >= 0) ::close(c.fd);
    }
    impl_->conns.clear();
    if (impl_->client_fd >= 0) {
        ::close(impl_->client_fd);
        impl_->client_fd = -1;
    }
    impl_->client_recv_buf.clear();
    impl_->next_peer_id = 1;
#endif
    impl_->connected = false;
}

bool WebSocketTransport::send(uint64_t peer_id, std::span<const std::byte> data, bool reliable) noexcept {
    (void)reliable;
    if (!impl_->connected || data.empty()) return false;
#if defined(__EMSCRIPTEN__)
    (void)peer_id;
    return ml_ws_send(reinterpret_cast<int>(data.data()), static_cast<int>(data.size())) != 0;
#elif !defined(_WIN32)
    if (impl_->server) {
        for (auto& c : impl_->conns) {
            if (c.peer_id != peer_id || c.fd < 0) continue;
            const auto frame = ws_build_frame(data, false);
            if (!ws_send_all(c.fd, frame.data(), frame.size())) return false;
            return true;
        }
        return false;
    }
    if (impl_->client_fd < 0) return false;
    const auto frame = ws_build_frame(data, true);
    return ws_send_all(impl_->client_fd, frame.data(), frame.size());
#else
    (void)peer_id;
    (void)data;
    return false;
#endif
}

void WebSocketTransport::poll(std::vector<NetPacket>& out) noexcept {
#if defined(__EMSCRIPTEN__)
    if (!impl_->connected) return;
    for (;;) {
        std::byte buf[4096];
        const int n = ml_ws_recv(reinterpret_cast<int>(buf), static_cast<int>(sizeof(buf)));
        if (n < 0) break;
        NetPacket pkt{};
        pkt.from = 0;
        pkt.data.assign(buf, buf + static_cast<size_t>(n));
        out.push_back(std::move(pkt));
    }
#elif !defined(_WIN32)
    if (impl_->server) {
        if (impl_->listen_fd >= 0) {
            for (;;) {
                const int cfd = ::accept(impl_->listen_fd, nullptr, nullptr);
                if (cfd < 0) break;
                timeval tv{1, 0};
                ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                std::string req;
                char buf[2048];
                while (req.find("\r\n\r\n") == std::string::npos) {
                    const ssize_t r = ::recv(cfd, buf, sizeof(buf), 0);
                    if (r <= 0) break;
                    req.append(buf, static_cast<size_t>(r));
                }
                const size_t kpos = req.find("Sec-WebSocket-Key:");
                if (kpos == std::string::npos) {
                    ::close(cfd);
                    continue;
                }
                size_t vstart = kpos + std::strlen("Sec-WebSocket-Key:");
                while (vstart < req.size() && (req[vstart] == ' ' || req[vstart] == '\t')) ++vstart;
                const size_t vend = req.find("\r\n", vstart);
                if (vend == std::string::npos || vend <= vstart) {
                    ::close(cfd);
                    continue;
                }
                const std::string accept = ws_accept_key(std::string_view(req).substr(vstart, vend - vstart));
                const std::string resp =
                    "HTTP/1.1 101 Switching Protocols\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: Upgrade\r\n"
                    "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
                if (!ws_send_all(cfd, resp.data(), resp.size())) {
                    ::close(cfd);
                    continue;
                }
                const int flags = ::fcntl(cfd, F_GETFL, 0);
                ::fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
                Impl::ServerConn conn{};
                conn.fd = cfd;
                conn.peer_id = impl_->next_peer_id++;
                impl_->conns.push_back(std::move(conn));
            }
        }
        for (size_t i = 0; i < impl_->conns.size();) {
            auto& c = impl_->conns[i];
            bool closed = false;
            uint8_t buf[4096];
            for (;;) {
                const ssize_t n = ::recv(c.fd, buf, sizeof(buf), MSG_DONTWAIT);
                if (n > 0) {
                    c.recv_buf.insert(c.recv_buf.end(), buf, buf + n);
                } else if (n == 0) {
                    closed = true;
                    break;
                } else {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (errno == EINTR) continue;
                    closed = true;
                    break;
                }
            }
            std::vector<std::vector<std::byte>> frames;
            ws_parse_frames(c.recv_buf, frames);
            for (auto& payload : frames) {
                NetPacket pkt{};
                pkt.from = c.peer_id;
                pkt.data = std::move(payload);
                out.push_back(std::move(pkt));
            }
            if (closed) {
                ::close(c.fd);
                impl_->conns.erase(impl_->conns.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        return;
    }
    if (impl_->client_fd < 0) return;
    uint8_t buf[4096];
    for (;;) {
        const ssize_t n = ::recv(impl_->client_fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n > 0) {
            impl_->client_recv_buf.insert(impl_->client_recv_buf.end(), buf, buf + n);
        } else if (n == 0) {
            impl_->connected = false;
            break;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            impl_->connected = false;
            break;
        }
    }
    std::vector<std::vector<std::byte>> frames;
    ws_parse_frames(impl_->client_recv_buf, frames);
    for (auto& payload : frames) {
        NetPacket pkt{};
        pkt.from = 0;
        pkt.data = std::move(payload);
        out.push_back(std::move(pkt));
    }
#else
    (void)out;
#endif
}

bool WebSocketTransport::is_connected() const noexcept {
    return impl_->connected;
}

uint64_t WebSocketTransport::local_peer_id() const noexcept {
    return impl_->local_id;
}

uint16_t WebSocketTransport::bound_port() const noexcept {
    return impl_->bound_port;
}

} // namespace moonlite::net
