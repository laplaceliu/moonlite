#include "moonlite/vfs/http_range.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#elif !defined(_WIN32)
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace moonlite {

namespace {

bool starts_with(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

std::string file_path_from_url(std::string_view url) {
    if (starts_with(url, "file://")) return std::string(url.substr(7));
    if (starts_with(url, "file:")) return std::string(url.substr(5));
    return std::string(url);
}

bool is_file_source(std::string_view url) noexcept {
    if (starts_with(url, "file://") || starts_with(url, "file:")) return true;
#if defined(__EMSCRIPTEN__)
    return false;
#else
    return url.find("://") == std::string_view::npos;
#endif
}

Result<std::vector<std::byte>> read_file_range(std::string_view url, uint64_t offset,
                                               uint64_t size) noexcept {
    const std::string path = file_path_from_url(url);
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return make_error(ErrorCode::IoError, "failed to open range source file");
    if (std::fseek(f, static_cast<long>(offset), SEEK_SET) != 0) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "failed to seek range source file");
    }
    std::vector<std::byte> out(static_cast<size_t>(size));
    const size_t got = size > 0 ? std::fread(out.data(), 1, static_cast<size_t>(size), f) : 0;
    std::fclose(f);
    if (got != static_cast<size_t>(size)) {
        return make_error(ErrorCode::IoError, "short read from range source file");
    }
    return out;
}

Result<uint64_t> file_total_size(std::string_view url) noexcept {
    const std::string path = file_path_from_url(url);
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return make_error(ErrorCode::NotFound, "range source file not found");
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "failed to size range source file");
    }
    const long sz = std::ftell(f);
    std::fclose(f);
    if (sz < 0) return make_error(ErrorCode::IoError, "failed to size range source file");
    return static_cast<uint64_t>(sz);
}

#if defined(__EMSCRIPTEN__)

EM_JS(int, ml_web_range_fetch_into, (const char* url, double off, double size, void* out, int cap), {
    if (typeof XMLHttpRequest === 'undefined') return -1;
    try {
        const xhr = new XMLHttpRequest();
        xhr.open('GET', UTF8ToString(url), false);
        xhr.responseType = 'arraybuffer';
        xhr.setRequestHeader('Range', 'bytes=' + off + '-' + (off + size - 1));
        xhr.send();
        if (xhr.status !== 206 && xhr.status !== 200) return -1;
        let u8 = new Uint8Array(xhr.response);
        if (xhr.status === 200 && off > 0) u8 = u8.subarray(off, off + size);
        else if (u8.length > size) u8 = u8.subarray(0, size);
        if (u8.length > cap) u8 = u8.subarray(0, cap);
        HEAPU8.set(u8, out);
        return u8.length;
    } catch (e) {
        return -1;
    }
});

EM_JS(double, ml_web_range_total_size, (const char* url), {
    if (typeof XMLHttpRequest === 'undefined') return 0;
    const u = UTF8ToString(url);
    try {
        const probe = new XMLHttpRequest();
        probe.open('GET', u, false);
        probe.responseType = 'arraybuffer';
        probe.setRequestHeader('Range', 'bytes=0-0');
        probe.send();
        const cr = probe.getResponseHeader('Content-Range');
        if (cr) {
            const slash = cr.lastIndexOf('/');
            if (slash >= 0) {
                const total = parseFloat(cr.substring(slash + 1));
                if (total > 0) return total;
            }
        }
        const cl = probe.getResponseHeader('Content-Length');
        if (probe.status === 200 && cl) return parseFloat(cl);
        if (probe.response) return probe.response.byteLength;
    } catch (e) {}
    return 0;
});

#elif !defined(_WIN32)

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool send_all(int fd, std::string_view data) noexcept {
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::vector<std::byte> decode_chunked_body(std::string_view body) {
    std::vector<std::byte> out;
    size_t pos = 0;
    while (pos < body.size()) {
        const size_t line_end = body.find("\r\n", pos);
        if (line_end == std::string_view::npos) break;
        const std::string_view line = body.substr(pos, line_end - pos);
        const size_t semi = line.find(';');
        const std::string_view hex = (semi == std::string_view::npos) ? line : line.substr(0, semi);
        uint64_t chunk_size = 0;
        for (char c : hex) {
            chunk_size <<= 4;
            if (c >= '0' && c <= '9') chunk_size |= static_cast<uint64_t>(c - '0');
            else if (c >= 'a' && c <= 'f') chunk_size |= static_cast<uint64_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') chunk_size |= static_cast<uint64_t>(c - 'A' + 10);
        }
        pos = line_end + 2;
        if (chunk_size == 0 || pos + chunk_size > body.size()) break;
        const auto* p = reinterpret_cast<const std::byte*>(body.data() + pos);
        out.insert(out.end(), p, p + chunk_size);
        pos += static_cast<size_t>(chunk_size) + 2;
    }
    return out;
}

Result<std::vector<std::byte>> http_get_range_posix(std::string_view url, uint64_t offset,
                                                    uint64_t size, uint64_t* out_total) noexcept {
    if (!starts_with(url, "http://")) {
        return make_error(ErrorCode::UnsupportedVersion, "only HTTP range URLs are supported natively");
    }
    const size_t host_begin = 7;
    const size_t path_begin = url.find('/', host_begin);
    const std::string_view hostport =
        (path_begin == std::string_view::npos) ? url.substr(host_begin) : url.substr(host_begin, path_begin - host_begin);
    const std::string path = (path_begin == std::string_view::npos) ? "/" : std::string(url.substr(path_begin));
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
    if (::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        return make_error(ErrorCode::IoError, "HTTP range host resolution failed");
    }
    int fd = -1;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(res);
    if (fd < 0) return make_error(ErrorCode::IoError, "HTTP range connect failed");

    std::string req;
    req += "GET " + path + " HTTP/1.0\r\n";
    req += "Host: " + host + "\r\n";
    req += "Range: bytes=" + std::to_string(offset) + "-" + std::to_string(offset + size - 1) + "\r\n";
    req += "Accept-Encoding: identity\r\n";
    req += "Connection: close\r\n\r\n";
    if (!send_all(fd, req)) {
        ::close(fd);
        return make_error(ErrorCode::IoError, "HTTP range send failed");
    }

    std::string response;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            response.append(buf, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else {
            ::close(fd);
            return make_error(ErrorCode::IoError, "HTTP range recv failed");
        }
    }
    ::close(fd);

    const size_t hdr_end = response.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        return make_error(ErrorCode::InvalidFormat, "HTTP range response missing headers");
    }
    const std::string_view header(response.data(), hdr_end);
    std::string_view body(response.data() + hdr_end + 4, response.size() - hdr_end - 4);
    const size_t line_end = header.find("\r\n");
    const std::string_view status_line = (line_end == std::string_view::npos) ? header : header.substr(0, line_end);
    const bool is_206 = status_line.find(" 206 ") != std::string_view::npos;
    const bool is_200 = status_line.find(" 200 ") != std::string_view::npos;
    if (!is_206 && !is_200) {
        return make_error(ErrorCode::IoError, "HTTP range request rejected");
    }

    bool chunked = false;
    size_t pos = (line_end == std::string_view::npos) ? header.size() : line_end + 2;
    while (pos < header.size()) {
        const size_t eol = header.find("\r\n", pos);
        const std::string_view line = (eol == std::string_view::npos) ? header.substr(pos) : header.substr(pos, eol - pos);
        const size_t colon = line.find(':');
        if (colon != std::string_view::npos) {
            const std::string name = lower_ascii(line.substr(0, colon));
            const std::string_view value = line.substr(colon + 1);
            if (name == "transfer-encoding" && lower_ascii(value).find("chunked") != std::string::npos) {
                chunked = true;
            } else if (name == "content-range" && out_total) {
                const size_t slash = value.rfind('/');
                if (slash != std::string_view::npos) {
                    uint64_t total = 0;
                    for (char c : value.substr(slash + 1)) {
                        if (c >= '0' && c <= '9') total = total * 10 + static_cast<uint64_t>(c - '0');
                    }
                    if (total > 0) *out_total = total;
                }
            }
        }
        if (eol == std::string_view::npos) break;
        pos = eol + 2;
    }

    std::vector<std::byte> bytes;
    if (chunked) {
        bytes = decode_chunked_body(body);
    } else {
        bytes.resize(body.size());
        if (!body.empty()) std::memcpy(bytes.data(), body.data(), body.size());
    }

    if (is_206) {
        if (bytes.size() > size) bytes.resize(static_cast<size_t>(size));
        if (bytes.size() != static_cast<size_t>(size)) {
            return make_error(ErrorCode::OutOfBounds, "HTTP 206 returned a short range");
        }
        return bytes;
    }
    if (offset + size > bytes.size()) {
        return make_error(ErrorCode::OutOfBounds, "HTTP 200 body smaller than requested range");
    }
    if (out_total && *out_total == 0) *out_total = bytes.size();
    std::vector<std::byte> out(static_cast<size_t>(size));
    if (size > 0) std::memcpy(out.data(), bytes.data() + offset, static_cast<size_t>(size));
    return out;
}

#endif

} // namespace

Result<std::vector<std::byte>> http_range_fetch(std::string_view url, uint64_t offset,
                                                 uint64_t size) noexcept {
    if (size == 0) return std::vector<std::byte>{};
    if (is_file_source(url)) return read_file_range(url, offset, size);
#if defined(__EMSCRIPTEN__)
    std::vector<std::byte> buf(static_cast<size_t>(size));
    const std::string u(url);
    const int n = ml_web_range_fetch_into(u.c_str(), static_cast<double>(offset),
                                          static_cast<double>(size), buf.data(),
                                          static_cast<int>(buf.size()));
    if (n < 0) return make_error(ErrorCode::IoError, "browser HTTP range fetch failed");
    buf.resize(static_cast<size_t>(n));
    return buf;
#elif !defined(_WIN32)
    return http_get_range_posix(url, offset, size, nullptr);
#else
    return make_error(ErrorCode::UnsupportedVersion, "HTTP range fetch is not available on native Windows");
#endif
}

Result<uint64_t> http_range_total_size(std::string_view url) noexcept {
    if (is_file_source(url)) return file_total_size(url);
#if defined(__EMSCRIPTEN__)
    const std::string u(url);
    const double total = ml_web_range_total_size(u.c_str());
    if (total <= 0.0) return make_error(ErrorCode::IoError, "browser HTTP content length probe failed");
    return static_cast<uint64_t>(total);
#elif !defined(_WIN32)
    uint64_t total = 0;
    auto probe = http_get_range_posix(url, 0, 1, &total);
    if (!probe) return std::unexpected(probe.error());
    if (total == 0) return make_error(ErrorCode::InvalidFormat, "HTTP content length missing");
    return total;
#else
    return make_error(ErrorCode::UnsupportedVersion, "HTTP range fetch is not available on native Windows");
#endif
}

} // namespace moonlite
