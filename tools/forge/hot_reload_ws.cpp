#include "hot_reload_ws.hpp"

#include "moonlite/core/log.hpp"
#include "moonlite/runtime/engine.hpp"
#include "moonlite/script/luau_vm.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

namespace moonlite::forge {

namespace {

// Minimal self-contained SHA-1 + Base64 for RFC 6455 Sec-WebSocket-Accept
inline uint32_t rotl32(uint32_t v, int n) noexcept { return (v << n) | (v >> (32 - n)); }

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

std::string compute_ws_accept(std::string_view client_key) noexcept {
    std::string combined(client_key);
    combined += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto digest = sha1(combined);
    return base64_encode(digest.data(), digest.size());
}

bool send_all(int fd, const void* data, size_t len) noexcept {
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, ptr + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::vector<uint8_t> build_ws_frame(std::span<const std::byte> payload, bool mask_client) noexcept {
    std::vector<uint8_t> frame;
    frame.reserve(payload.size() + 14);
    frame.push_back(0x82u); // FIN=1, opcode=2 (binary)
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
        const uint8_t mkey[4]{
            static_cast<uint8_t>(r & 0xFF),
            static_cast<uint8_t>((r >> 8) & 0xFF),
            static_cast<uint8_t>((r >> 16) & 0xFF),
            static_cast<uint8_t>((r >> 24) & 0xFF),
        };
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

bool read_luau_file(const std::filesystem::path& p, std::string& out) noexcept {
    std::FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::rewind(f);
    if (sz < 0) { std::fclose(f); return false; }
    out.resize(static_cast<size_t>(sz));
    const bool ok = (sz == 0) || std::fread(out.data(), 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz);
    std::fclose(f);
    return ok;
}

bool read_file_bytes(const std::filesystem::path& p, std::vector<std::byte>& out) noexcept {
    std::FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::rewind(f);
    if (sz < 0) { std::fclose(f); return false; }
    out.resize(static_cast<size_t>(sz));
    const bool ok = (sz == 0) || std::fread(out.data(), 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz);
    std::fclose(f);
    return ok;
}

// Entry point selection mirrors cmake/slang_to_header.py so hot-reloaded WGSL matches the
// pipelines compiled into the shipping build.
const char* shader_entry_for(std::string_view stem) noexcept {
    if (stem == "gpu_cull" || stem == "cluster_light" || stem == "hiz_downsample" ||
        stem == "gpu_particles_sim" || stem == "gpu_swarm_sim" || stem == "gpu_bullets_sim" ||
        stem == "gpu_foliage_cull" || stem == "gpu_cloth_sim") {
        return "cs_main";
    }
    if (stem == "depth_prepass") return "vs_main";
    return nullptr; // slangc emits every entry point
}

bool compile_slang_to_wgsl(const std::filesystem::path& src, const std::string& slangc,
                           std::vector<std::byte>& out) noexcept {
    const std::string stem = src.stem().string();
    const auto tmp = std::filesystem::temp_directory_path() / ("moonlite_hr_" + stem + ".wgsl");
    std::string cmd = "\"" + slangc + "\" \"" + src.string() + "\" -target wgsl -matrix-layout-column-major";
    if (const char* entry = shader_entry_for(stem)) {
        cmd += " -entry ";
        cmd += entry;
    }
    cmd += " -o \"" + tmp.string() + "\" > /dev/null 2>&1";
    if (std::system(cmd.c_str()) != 0) return false;
    const bool ok = read_file_bytes(tmp, out);
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    return ok && !out.empty();
}

} // namespace

std::vector<std::byte> HotReloadPacket::encode() const noexcept {
    std::vector<std::byte> out;
    out.reserve(11 + path.size() + payload.size());
    auto write_u16 = [&](uint16_t v) {
        out.push_back(static_cast<std::byte>(v & 0xFF));
        out.push_back(static_cast<std::byte>((v >> 8) & 0xFF));
    };
    auto write_u32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFF));
    };
    write_u32(kMagicV2);
    out.push_back(static_cast<std::byte>(static_cast<uint8_t>(kind)));
    write_u16(static_cast<uint16_t>(path.size()));
    const auto pb = std::as_bytes(std::span{path.data(), path.size()});
    out.insert(out.end(), pb.begin(), pb.end());
    write_u32(static_cast<uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

Result<HotReloadPacket> HotReloadPacket::decode(std::span<const std::byte> data) noexcept {
    if (data.size() < 10) return make_error(ErrorCode::InvalidFormat, "packet truncated");
    auto read_u16 = [&](size_t off) -> uint16_t {
        return uint16_t(uint8_t(data[off])) | (uint16_t(uint8_t(data[off + 1])) << 8);
    };
    auto read_u32 = [&](size_t off) -> uint32_t {
        return uint32_t(uint8_t(data[off])) | (uint32_t(uint8_t(data[off + 1])) << 8) |
               (uint32_t(uint8_t(data[off + 2])) << 16) | (uint32_t(uint8_t(data[off + 3])) << 24);
    };

    const uint32_t magic = read_u32(0);
    HotReloadPacket pkt;

    if (magic == kMagicV2) {
        // v2: magic + u8 kind + u16 path_len + path + u32 len + payload
        const uint16_t plen = read_u16(5);
        if (data.size() < 7 + size_t(plen) + 4) return make_error(ErrorCode::OutOfBounds, "path out of bounds");
        pkt.kind = static_cast<HotReloadKind>(static_cast<uint8_t>(data[4]));
        pkt.path.assign(reinterpret_cast<const char*>(data.data() + 7), plen);
        const uint32_t blen = read_u32(7 + plen);
        const size_t boff = 11 + plen;
        if (blen > data.size() - boff) return make_error(ErrorCode::OutOfBounds, "payload out of bounds");
        pkt.payload.assign(data.begin() + static_cast<ptrdiff_t>(boff),
                            data.begin() + static_cast<ptrdiff_t>(boff + blen));
        return pkt;
    }

    if (magic != kMagic) return make_error(ErrorCode::InvalidFormat, "invalid MLHR magic");

    // v1 (script only): magic + u16 module_name_len + module_name + u32 len + bytecode
    const uint16_t nlen = read_u16(4);
    if (data.size() < 6 + size_t(nlen) + 4) return make_error(ErrorCode::OutOfBounds, "name out of bounds");
    pkt.kind = HotReloadKind::Script;
    pkt.path.assign(reinterpret_cast<const char*>(data.data() + 6), nlen);
    const uint32_t blen = read_u32(6 + nlen);
    const size_t boff = 10 + nlen;
    if (blen > data.size() - boff) return make_error(ErrorCode::OutOfBounds, "bytecode out of bounds");
    pkt.payload.assign(data.begin() + static_cast<ptrdiff_t>(boff),
                        data.begin() + static_cast<ptrdiff_t>(boff + blen));
    return pkt;
}

HotReloadWsServer::~HotReloadWsServer() noexcept {
    stop();
}

VoidResult HotReloadWsServer::start(std::string watch_dir, uint16_t port) noexcept {
    stop();
    watch_dir_ = std::move(watch_dir);

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) return make_error(ErrorCode::IoError, "socket() failed");

    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return make_error(ErrorCode::IoError, "bind() failed");
    }

    socklen_t alen = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &alen) == 0) {
        port_ = ntohs(addr.sin_port);
    }

    if (::listen(listen_fd_, 16) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return make_error(ErrorCode::IoError, "listen() failed");
    }

    // Non-blocking listen socket
    const int flags = ::fcntl(listen_fd_, F_GETFL, 0);
    ::fcntl(listen_fd_, F_SETFL, flags | O_NONBLOCK);

    // Seed initial mtimes
    mtimes_.clear();
    std::error_code ec;
    if (std::filesystem::exists(watch_dir_, ec)) {
        for (const auto& e : std::filesystem::recursive_directory_iterator(watch_dir_, ec)) {
            if (!e.is_regular_file(ec)) continue;
            const std::string ext = e.path().extension().string();
            if (ext != ".luau" && ext != ".scene" && ext != ".mat" && ext != ".slang") continue;
            mtimes_[e.path().string()] = e.last_write_time(ec);
        }
    }

    if (slangc_path_.empty()) {
        if (const char* env = std::getenv("MOONLITE_SLANGC")) slangc_path_ = env;
        else slangc_path_ = "slangc";
    }

    running_.store(true, std::memory_order_release);
    bg_thread_ = std::thread([this] { accept_loop(); });
    return {};
}

void HotReloadWsServer::stop() noexcept {
    running_.store(false, std::memory_order_release);
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (bg_thread_.joinable()) {
        bg_thread_.join();
    }
    std::lock_guard lock(clients_mutex_);
    for (int fd : client_fds_) {
        ::close(fd);
    }
    client_fds_.clear();
}

void HotReloadWsServer::accept_pending_clients() noexcept {
    if (listen_fd_ < 0) return;
    while (true) {
        const int cfd = ::accept(listen_fd_, nullptr, nullptr);
        if (cfd < 0) break;

        // Read HTTP WebSocket Upgrade handshake (brief blocking read with timeout)
        timeval tv{1, 0};
        ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        char req[2048]{};
        const ssize_t r = ::recv(cfd, req, sizeof(req) - 1, 0);
        if (r <= 0) {
            ::close(cfd);
            continue;
        }
        const std::string_view sv(req, static_cast<size_t>(r));
        const size_t kpos = sv.find("Sec-WebSocket-Key:");
        if (kpos == std::string_view::npos) {
            ::close(cfd);
            continue;
        }
        size_t vstart = kpos + std::strlen("Sec-WebSocket-Key:");
        while (vstart < sv.size() && (sv[vstart] == ' ' || sv[vstart] == '\t')) ++vstart;
        size_t vend = sv.find("\r\n", vstart);
        if (vend == std::string_view::npos) vend = sv.size();
        const std::string accept_key = compute_ws_accept(sv.substr(vstart, vend - vstart));

        const std::string resp =
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " + accept_key + "\r\n\r\n";
        if (!send_all(cfd, resp.data(), resp.size())) {
            ::close(cfd);
            continue;
        }
        const int cflags = ::fcntl(cfd, F_GETFL, 0);
        ::fcntl(cfd, F_SETFL, cflags | O_NONBLOCK);
        std::lock_guard lock(clients_mutex_);
        client_fds_.push_back(cfd);
    }
}

void HotReloadWsServer::accept_loop() noexcept {
    while (running_.load(std::memory_order_acquire)) {
        accept_pending_clients();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void HotReloadWsServer::broadcast_binary(std::span<const std::byte> payload) noexcept {
    const auto frame = build_ws_frame(payload, false);
    std::lock_guard lock(clients_mutex_);
    for (auto it = client_fds_.begin(); it != client_fds_.end();) {
        if (!send_all(*it, frame.data(), frame.size())) {
            ::close(*it);
            it = client_fds_.erase(it);
        } else {
            ++it;
        }
    }
}

uint32_t HotReloadWsServer::poll_once_and_broadcast() noexcept {
    accept_pending_clients();
    uint32_t pushed = 0;
    std::error_code ec;
    if (!std::filesystem::exists(watch_dir_, ec)) return 0;

    for (const auto& e : std::filesystem::recursive_directory_iterator(watch_dir_, ec)) {
        if (!e.is_regular_file(ec)) continue;

        const std::string ext = e.path().extension().string();
        HotReloadKind kind = HotReloadKind::Script;
        if (ext == ".luau") {
            kind = HotReloadKind::Script;
        } else if (ext == ".scene") {
            kind = HotReloadKind::Scene;
        } else if (ext == ".mat") {
            kind = HotReloadKind::Material;
        } else if (ext == ".slang") {
            kind = HotReloadKind::Shader;
        } else {
            continue;
        }

        const std::string pstr = e.path().string();
        const auto mtime = e.last_write_time(ec);
        if (const auto it = mtimes_.find(pstr); it != mtimes_.end() && it->second == mtime) continue;
        mtimes_[pstr] = mtime;

        HotReloadPacket pkt;
        pkt.kind = kind;
        pkt.path = std::filesystem::relative(e.path(), watch_dir_, ec).generic_string();

        if (kind == HotReloadKind::Script) {
            std::string src;
            if (!read_luau_file(e.path(), src)) continue;
            auto bc = script::LuauVm::compile_source(src, 1);
            if (!bc) {
                log_message(LogLevel::Error, "Forge", "hot-reload compile failed: " + pkt.path);
                continue;
            }
            pkt.payload = std::move(*bc);
        } else if (kind == HotReloadKind::Shader) {
            if (!compile_slang_to_wgsl(e.path(), slangc_path_, pkt.payload)) {
                log_message(LogLevel::Error, "Forge", "slangc failed for " + pkt.path);
                continue;
            }
        } else {
            if (!read_file_bytes(e.path(), pkt.payload) || pkt.payload.empty()) continue;
        }

        broadcast_binary(pkt.encode());
        ++pushed;
    }
    return pushed;
}

size_t HotReloadWsServer::client_count() const noexcept {
    std::lock_guard lock(clients_mutex_);
    return client_fds_.size();
}

// ---------------- HotReloadWsClient ----------------

HotReloadWsClient::~HotReloadWsClient() noexcept {
    disconnect();
}

VoidResult HotReloadWsClient::connect(std::string_view host, uint16_t port) noexcept {
    disconnect();
    sock_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd_ < 0) return make_error(ErrorCode::IoError, "client socket() failed");

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    const std::string hstr(host);
    if (::inet_pton(AF_INET, hstr.c_str(), &addr.sin_addr) != 1) {
        ::close(sock_fd_);
        sock_fd_ = -1;
        return make_error(ErrorCode::InvalidArgument, "invalid host IP");
    }
    if (::connect(sock_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(sock_fd_);
        sock_fd_ = -1;
        return make_error(ErrorCode::IoError, "connect() failed");
    }

    const std::string req =
        "GET / HTTP/1.1\r\n"
        "Host: " + hstr + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    if (!send_all(sock_fd_, req.data(), req.size())) {
        disconnect();
        return make_error(ErrorCode::IoError, "WS handshake send failed");
    }

    char resp[1024]{};
    const ssize_t r = ::recv(sock_fd_, resp, sizeof(resp) - 1, 0);
    if (r <= 0 || std::string_view(resp, static_cast<size_t>(r)).find("101") == std::string_view::npos) {
        disconnect();
        return make_error(ErrorCode::IoError, "WS handshake 101 failed");
    }

    const int flags = ::fcntl(sock_fd_, F_GETFL, 0);
    ::fcntl(sock_fd_, F_SETFL, flags | O_NONBLOCK);
    return {};
}

void HotReloadWsClient::disconnect() noexcept {
    if (sock_fd_ >= 0) {
        ::close(sock_fd_);
        sock_fd_ = -1;
    }
    recv_buf_.clear();
}

Result<std::vector<HotReloadPacket>> HotReloadWsClient::poll_packets() noexcept {
    if (sock_fd_ < 0) return make_error(ErrorCode::IoError, "not connected");

    uint8_t tmp[4096];
    while (true) {
        const ssize_t r = ::recv(sock_fd_, tmp, sizeof(tmp), 0);
        if (r > 0) {
            recv_buf_.insert(recv_buf_.end(), tmp, tmp + r);
        } else {
            break;
        }
    }

    std::vector<HotReloadPacket> out;
    size_t pos = 0;
    while (recv_buf_.size() - pos >= 2) {
        const uint8_t b1 = recv_buf_[pos + 1];
        const bool masked = (b1 & 0x80u) != 0;
        uint64_t plen = (b1 & 0x7Fu);
        size_t hdr_len = 2;
        if (plen == 126) {
            if (recv_buf_.size() - pos < 4) break;
            plen = (uint64_t(recv_buf_[pos + 2]) << 8) | recv_buf_[pos + 3];
            hdr_len = 4;
        } else if (plen == 127) {
            if (recv_buf_.size() - pos < 10) break;
            plen = 0;
            for (int i = 0; i < 8; ++i) plen = (plen << 8) | recv_buf_[pos + 2 + i];
            hdr_len = 10;
        }
        const size_t mask_len = masked ? 4 : 0;
        if (recv_buf_.size() - pos < hdr_len + mask_len + plen) break;

        const uint8_t* payload_ptr = recv_buf_.data() + pos + hdr_len + mask_len;
        auto pkt = HotReloadPacket::decode(
            std::as_bytes(std::span{payload_ptr, static_cast<size_t>(plen)}));
        if (pkt) out.push_back(std::move(*pkt));
        pos += hdr_len + mask_len + static_cast<size_t>(plen);
    }
    if (pos > 0) {
        recv_buf_.erase(recv_buf_.begin(), recv_buf_.begin() + static_cast<ptrdiff_t>(pos));
    }
    return out;
}

Result<uint32_t> HotReloadWsClient::poll_and_apply(MoonLiteEngine& engine) noexcept {
    auto pkts = poll_packets();
    if (!pkts) return std::unexpected(pkts.error());

    static_assert(static_cast<uint8_t>(HotReloadKind::Script) == static_cast<uint8_t>(AssetKind::Script));
    static_assert(static_cast<uint8_t>(HotReloadKind::Scene) == static_cast<uint8_t>(AssetKind::Scene));
    static_assert(static_cast<uint8_t>(HotReloadKind::Material) == static_cast<uint8_t>(AssetKind::Material));
    static_assert(static_cast<uint8_t>(HotReloadKind::Shader) == static_cast<uint8_t>(AssetKind::Shader));

    uint32_t applied = 0;
    for (auto& pkt : *pkts) {
        const auto kind = static_cast<AssetKind>(static_cast<uint8_t>(pkt.kind));
        if (auto r = engine.hot_reload_asset(kind, pkt.path, pkt.payload); r) {
            ++applied;
        } else {
            log_message(LogLevel::Error, "Forge", "hot reload failed for " + pkt.path);
        }
    }
    return applied;
}

} // namespace moonlite::forge
