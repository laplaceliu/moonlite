#include "daemon_ws.hpp"

#include "daemon.hpp"

#include <atomic>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketFd = SOCKET;
static constexpr SocketFd kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketFd = int;
static constexpr SocketFd kInvalidSocket = -1;
#endif

namespace moonlite::forge {

namespace {

[[maybe_unused]] SocketFd invalid_socket() noexcept { return kInvalidSocket; }
void close_socket(SocketFd fd) noexcept {
    if (fd == kInvalidSocket) return;
#ifdef _WIN32
    closesocket(fd);
#else
    ::close(fd);
#endif
}

bool set_nonblocking(SocketFd fd) noexcept {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(fd, FIONBIO, &mode) == 0;
#else
    const int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

uint32_t rotl32(uint32_t v, int n) noexcept { return (v << n) | (v >> (32 - n)); }

std::array<uint8_t, 20> sha1(std::string_view msg) noexcept {
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    std::vector<uint8_t> buf(msg.begin(), msg.end());
    const uint64_t bit_len = static_cast<uint64_t>(buf.size()) * 8ULL;
    buf.push_back(0x80u);
    while ((buf.size() % 64) != 56) buf.push_back(0);
    for (int i = 7; i >= 0; --i) buf.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFF));
    for (size_t off = 0; off < buf.size(); off += 64) {
        uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(buf[off + i * 4]) << 24) |
                   (uint32_t(buf[off + i * 4 + 1]) << 16) |
                   (uint32_t(buf[off + i * 4 + 2]) << 8) |
                   uint32_t(buf[off + i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rotl32(b, 30); b = a; a = temp;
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

std::string base64_encode(const uint8_t* data, size_t len) noexcept {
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

std::string websocket_accept(std::string_view client_key) noexcept {
    std::string combined(client_key);
    combined += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto digest = sha1(combined);
    return base64_encode(digest.data(), digest.size());
}

bool send_all(SocketFd fd, const void* data, size_t len) noexcept {
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        const int n = ::send(fd, reinterpret_cast<const char*>(ptr + sent), static_cast<int>(len - sent), 0);
#else
        const ssize_t n = ::send(fd, ptr + sent, len - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool send_text_frame(SocketFd fd, std::string_view text) noexcept {
    std::vector<uint8_t> frame;
    frame.reserve(text.size() + 10);
    frame.push_back(0x81u); // FIN + text
    if (text.size() < 126) {
        frame.push_back(static_cast<uint8_t>(text.size()));
    } else if (text.size() <= 65535) {
        frame.push_back(126u);
        frame.push_back(static_cast<uint8_t>((text.size() >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(text.size() & 0xFF));
    } else {
        frame.push_back(127u);
        const uint64_t sz = text.size();
        for (int i = 7; i >= 0; --i) frame.push_back(static_cast<uint8_t>((sz >> (i * 8)) & 0xFF));
    }
    frame.insert(frame.end(), text.begin(), text.end());
    return send_all(fd, frame.data(), frame.size());
}

struct WsClient {
    SocketFd fd{kInvalidSocket};
    std::vector<uint8_t> buffer;
    bool handshake_done{false};
    std::vector<uint8_t> fragmented;
    uint8_t fragment_opcode{0};
};

bool read_available(WsClient& client) noexcept {
    uint8_t buf[4096];
    bool got_any = false;
    for (;;) {
#ifdef _WIN32
        const int n = ::recv(client.fd, reinterpret_cast<char*>(buf), sizeof(buf), 0);
#else
        const ssize_t n = ::recv(client.fd, buf, sizeof(buf), 0);
#endif
        if (n > 0) {
            client.buffer.insert(client.buffer.end(), buf, buf + n);
            got_any = true;
            if (static_cast<size_t>(n) < sizeof(buf)) break;
            continue;
        }
        if (n == 0) return false;
#ifdef _WIN32
        if (WSAGetLastError() == WSAEWOULDBLOCK) break;
#else
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
#endif
        return false;
    }
    return got_any || !client.buffer.empty();
}

bool complete_handshake(WsClient& client) noexcept {
    if (client.handshake_done) return true;
    const std::string_view data(reinterpret_cast<const char*>(client.buffer.data()), client.buffer.size());
    const size_t header_end = data.find("\r\n\r\n");
    if (header_end == std::string_view::npos) return true;
    const std::string header(data.substr(0, header_end));
    const std::string key_prefix = "sec-websocket-key:";
    std::string key;
    size_t pos = 0;
    while (pos < header.size()) {
        size_t eol = header.find("\r\n", pos);
        if (eol == std::string::npos) eol = header.size();
        std::string line = header.substr(pos, eol - pos);
        for (char& c : line) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        if (line.rfind(key_prefix, 0) == 0) {
            key = line.substr(key_prefix.size());
            while (!key.empty() && (key.front() == ' ' || key.front() == '\t')) key.erase(key.begin());
            while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
            break;
        }
        pos = eol + 2;
    }
    if (key.empty()) return false;
    const std::string response =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + websocket_accept(key) + "\r\n\r\n";
    if (!send_all(client.fd, response.data(), response.size())) return false;
    client.buffer.erase(client.buffer.begin(), client.buffer.begin() + static_cast<ptrdiff_t>(header_end + 4));
    client.handshake_done = true;
    return true;
}

bool dispatch_frames(WsClient& client, const std::function<std::string(std::string_view)>& handler) {
    for (;;) {
        if (client.buffer.size() < 2) return true;
        const uint8_t b0 = client.buffer[0];
        const uint8_t b1 = client.buffer[1];
        const bool fin = (b0 & 0x80u) != 0;
        const uint8_t opcode = b0 & 0x0Fu;
        const bool masked = (b1 & 0x80u) != 0;
        uint64_t payload_len = b1 & 0x7Fu;
        size_t header_len = 2;
        if (payload_len == 126) {
            if (client.buffer.size() < 4) return true;
            payload_len = (static_cast<uint64_t>(client.buffer[2]) << 8) | client.buffer[3];
            header_len = 4;
        } else if (payload_len == 127) {
            if (client.buffer.size() < 10) return true;
            payload_len = 0;
            for (int i = 0; i < 8; ++i) payload_len = (payload_len << 8) | client.buffer[2 + i];
            header_len = 10;
        }
        if (payload_len > 16ULL * 1024ULL * 1024ULL) return false;
        const size_t mask_len = masked ? 4 : 0;
        if (client.buffer.size() < header_len + mask_len + payload_len) return true;
        const uint8_t* mask = client.buffer.data() + header_len;
        std::vector<uint8_t> payload(payload_len);
        const uint8_t* src = client.buffer.data() + header_len + mask_len;
        for (size_t i = 0; i < payload_len; ++i) {
            payload[i] = masked ? (src[i] ^ mask[i % 4]) : src[i];
        }
        client.buffer.erase(client.buffer.begin(),
                            client.buffer.begin() + static_cast<ptrdiff_t>(header_len + mask_len + payload_len));
        if (opcode == 0x8) { // close
            return false;
        }
        if (opcode == 0x9) { // ping -> pong
            std::vector<uint8_t> pong;
            pong.push_back(0x8Au);
            pong.push_back(static_cast<uint8_t>(payload.size()));
            pong.insert(pong.end(), payload.begin(), payload.end());
            (void)send_all(client.fd, pong.data(), pong.size());
            continue;
        }
        if (opcode == 0xA) continue; // pong
        if (opcode == 0x1 || opcode == 0x2) {
            client.fragmented.clear();
            client.fragment_opcode = opcode;
            client.fragmented = std::move(payload);
        } else if (opcode == 0x0) {
            if (client.fragment_opcode == 0) return false;
            client.fragmented.insert(client.fragmented.end(), payload.begin(), payload.end());
        } else {
            continue;
        }
        if (!fin) continue;
        const std::string_view body(reinterpret_cast<const char*>(client.fragmented.data()),
                                    client.fragmented.size());
        const std::string response = handler(body);
        if (!response.empty()) {
            if (!send_text_frame(client.fd, response)) return false;
        }
        client.fragmented.clear();
        client.fragment_opcode = 0;
    }
}

} // namespace

int run_ws_daemon(std::string default_workspace, uint16_t port) {
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "forge daemon ws: WSAStartup failed\n");
        return 1;
    }
#endif
    DaemonServer daemon(default_workspace);
    auto handler = [&](std::string_view body) { return daemon.handle_json(body); };

    SocketFd listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd == kInvalidSocket) {
        std::fprintf(stderr, "forge daemon ws: socket failed\n");
        return 1;
    }
    int reuse = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_fd, 8) != 0) {
        std::fprintf(stderr, "forge daemon ws: bind/listen failed on port %u\n", port);
        close_socket(listen_fd);
        return 1;
    }
    socklen_t addr_len = sizeof(addr);
    getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &addr_len);
    const uint16_t bound_port = ntohs(addr.sin_port);
    set_nonblocking(listen_fd);
    std::printf("MoonLite Forge daemon WebSocket listening on ws://127.0.0.1:%u\n", bound_port);
    std::fflush(stdout);

    std::vector<WsClient> clients;
    while (!daemon.shutdown_requested()) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(listen_fd, &readfds);
        SocketFd max_fd = listen_fd;
        for (const auto& c : clients) {
            FD_SET(c.fd, &readfds);
            if (c.fd > max_fd) max_fd = c.fd;
        }
        timeval tv{};
        tv.tv_usec = 50 * 1000;
#ifdef _WIN32
        const int ready = select(0, &readfds, nullptr, nullptr, &tv);
#else
        const int ready = select(max_fd + 1, &readfds, nullptr, nullptr, &tv);
#endif
        if (ready > 0 && FD_ISSET(listen_fd, &readfds)) {
            for (;;) {
                sockaddr_in peer{};
                socklen_t plen = sizeof(peer);
                SocketFd cfd = ::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer), &plen);
                if (cfd == kInvalidSocket) break;
                set_nonblocking(cfd);
                clients.push_back(WsClient{});
                clients.back().fd = cfd;
            }
        }
        for (size_t i = 0; i < clients.size();) {
            WsClient& c = clients[i];
            bool alive = true;
            if (ready > 0 && FD_ISSET(c.fd, &readfds)) {
                alive = read_available(c);
                if (alive && !complete_handshake(c)) alive = false;
                if (alive && c.handshake_done) {
                    alive = dispatch_frames(c, handler);
                }
            }
            if (!alive) {
                close_socket(c.fd);
                clients.erase(clients.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
            ++i;
        }
        for (const std::string& note : daemon.drain_notifications()) {
            for (auto& c : clients) {
                if (c.handshake_done) (void)send_text_frame(c.fd, note);
            }
        }
    }
    for (auto& c : clients) close_socket(c.fd);
    close_socket(listen_fd);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}

} // namespace moonlite::forge
