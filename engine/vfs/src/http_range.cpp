#include "moonlite/vfs/http_range.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#if MOONLITE_HAS_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif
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

EM_JS(int, ml_web_range_prefetch_start, (const char* url, double off, double size), {
    if (typeof fetch === 'undefined') return 0;
    if (!window.__mlAsyncRanges) window.__mlAsyncRanges = { next: 1, reqs: {} };
    const store = window.__mlAsyncRanges;
    const id = store.next++;
    const req = { state: 0, data: null };
    store.reqs[id] = req;
    try {
        fetch(UTF8ToString(url), {
            headers: { 'Range': 'bytes=' + off + '-' + (off + size - 1) }
        }).then((r) => {
            if (!r.ok && r.status !== 206) throw new Error('http ' + r.status);
            return r.arrayBuffer();
        }).then((buf) => {
            req.data = new Uint8Array(buf);
            req.state = 1;
        }).catch(() => { req.state = 2; });
    } catch (e) {
        req.state = 2;
    }
    return id;
});

EM_JS(int, ml_web_range_prefetch_poll, (int id, void* out, int cap), {
    const store = window.__mlAsyncRanges;
    const req = store && store.reqs[id];
    if (!req) return -1;
    if (req.state === 0) return 0;
    if (req.state === 2) {
        delete store.reqs[id];
        return -1;
    }
    const data = req.data || new Uint8Array(0);
    const n = Math.min(data.length, cap);
    HEAPU8.set(data.subarray(0, n), out);
    delete store.reqs[id];
    return n;
});

EM_JS(void, ml_web_range_prefetch_cancel, (int id), {
    const store = window.__mlAsyncRanges;
    if (store && store.reqs && store.reqs[id]) delete store.reqs[id];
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
    const bool https = starts_with(url, "https://");
    if (!https && !starts_with(url, "http://")) {
        return make_error(ErrorCode::UnsupportedVersion, "only HTTP(S) range URLs are supported natively");
    }
#if !MOONLITE_HAS_OPENSSL
    if (https) {
        return make_error(ErrorCode::UnsupportedVersion, "HTTPS range support requires OpenSSL");
    }
#endif
    const size_t host_begin = https ? 8 : 7;
    const size_t path_begin = url.find('/', host_begin);
    const std::string_view hostport_view =
        (path_begin == std::string_view::npos) ? url.substr(host_begin) : url.substr(host_begin, path_begin - host_begin);
    const std::string hostport(hostport_view);
    const std::string path = (path_begin == std::string_view::npos) ? "/" : std::string(url.substr(path_begin));
    std::string host(hostport);
    std::string port = https ? "443" : "80";
    if (const size_t colon = hostport.rfind(':'); colon != std::string_view::npos) {
        host = hostport.substr(0, colon);
        port = hostport.substr(colon + 1);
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
    req += "GET " + path + " HTTP/1.1\r\n";
    req += "Host: " + hostport + "\r\n";
    req += "Range: bytes=" + std::to_string(offset) + "-" + std::to_string(offset + size - 1) + "\r\n";
    req += "Accept-Encoding: identity\r\n";
    req += "Connection: close\r\n\r\n";

    std::string response;
    if (https) {
#if MOONLITE_HAS_OPENSSL
        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) {
            ::close(fd);
            return make_error(ErrorCode::InternalError, "failed to create TLS context");
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        (void)SSL_CTX_set_default_verify_paths(ctx);
        const char* ca_file = std::getenv("MOONLITE_TLS_CA_FILE");
        if (ca_file && *ca_file) {
            (void)SSL_CTX_load_verify_locations(ctx, ca_file, nullptr);
        }
        SSL* ssl = SSL_new(ctx);
        bool ok = ssl != nullptr;
        if (ssl) {
            SSL_set_fd(ssl, fd);
            (void)SSL_set_tlsext_host_name(ssl, host.c_str());
            (void)SSL_set1_host(ssl, host.c_str());
            ok = SSL_connect(ssl) == 1 && SSL_get_verify_result(ssl) == X509_V_OK;
        }
        if (ok) {
            size_t sent = 0;
            while (sent < req.size()) {
                const int n = SSL_write(ssl, req.data() + sent, static_cast<int>(req.size() - sent));
                if (n <= 0) {
                    ok = false;
                    break;
                }
                sent += static_cast<size_t>(n);
            }
        }
        if (ok) {
            char buf[4096];
            for (;;) {
                const int n = SSL_read(ssl, buf, sizeof(buf));
                if (n > 0) {
                    response.append(buf, static_cast<size_t>(n));
                    continue;
                }
                const int err = SSL_get_error(ssl, n);
                if (err == SSL_ERROR_ZERO_RETURN || err == SSL_ERROR_SYSCALL) break;
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) continue;
                if (!response.empty()) break; // tolerate servers closing TLS without close_notify
                ok = false;
                break;
            }
        }
        if (ssl) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        SSL_CTX_free(ctx);
        ::close(fd);
        if (!ok) {
            return make_error(ErrorCode::IoError, "HTTPS range request failed (TLS handshake/verify/read)");
        }
#else
        ::close(fd);
        return make_error(ErrorCode::UnsupportedVersion, "HTTPS range support requires OpenSSL");
#endif
    } else {
        if (!send_all(fd, req)) {
            ::close(fd);
            return make_error(ErrorCode::IoError, "HTTP range send failed");
        }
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
    }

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

#elif defined(_WIN32)

std::wstring widen_utf8(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

Result<std::vector<std::byte>> http_get_range_winhttp(std::string_view url, uint64_t offset,
                                                      uint64_t size, uint64_t* out_total) noexcept {
    const bool https = starts_with(url, "https://");
    if (!https && !starts_with(url, "http://")) {
        return make_error(ErrorCode::UnsupportedVersion, "only HTTP(S) range URLs are supported natively");
    }
    const size_t host_begin = https ? 8 : 7;
    const size_t path_begin = url.find('/', host_begin);
    const std::string_view hostport =
        (path_begin == std::string_view::npos) ? url.substr(host_begin) : url.substr(host_begin, path_begin - host_begin);
    const std::string path = (path_begin == std::string_view::npos) ? "/" : std::string(url.substr(path_begin));
    std::string host(hostport);
    INTERNET_PORT port = https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    if (const size_t colon = hostport.rfind(':'); colon != std::string_view::npos) {
        host = std::string(hostport.substr(0, colon));
        port = static_cast<INTERNET_PORT>(std::strtoul(std::string(hostport.substr(colon + 1)).c_str(), nullptr, 10));
    }

    const std::wstring whost = widen_utf8(host);
    const std::wstring wpath = widen_utf8(path);
    HINTERNET session = WinHttpOpen(L"MoonLite/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return make_error(ErrorCode::IoError, "WinHttpOpen failed");
    HINTERNET connect = WinHttpConnect(session, whost.c_str(), port, 0);
    if (!connect) {
        WinHttpCloseHandle(session);
        return make_error(ErrorCode::IoError, "WinHttpConnect failed");
    }
    HINTERNET req = WinHttpOpenRequest(connect, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       https ? WINHTTP_FLAG_SECURE : 0);
    if (!req) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return make_error(ErrorCode::IoError, "WinHttpOpenRequest failed");
    }
    std::wstring range_headers = L"Range: bytes=" + std::to_wstring(offset) + L"-" +
                                 std::to_wstring(offset + size - 1) +
                                 L"\r\nAccept-Encoding: identity\r\n";
    bool ok = (WinHttpSendRequest(req, range_headers.c_str(), static_cast<DWORD>(-1L),
                                  WINHTTP_NO_REQUEST_DATA, 0, 0, 0) != 0);
    if (ok) ok = (WinHttpReceiveResponse(req, nullptr) != 0);
    DWORD status = 0;
    if (ok) {
        DWORD status_size = sizeof(status);
        ok = WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX) != 0;
    }
    if (ok && status != 206 && status != 200) ok = false;
    if (ok && out_total) {
        wchar_t header[256]{};
        DWORD header_len = sizeof(header);
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                                header, &header_len, WINHTTP_NO_HEADER_INDEX)) {
            std::wstring value(header, header_len / sizeof(wchar_t));
            const size_t slash = value.rfind(L'/');
            if (slash != std::wstring::npos) {
                const uint64_t total = _wcstoui64(value.c_str() + slash + 1, nullptr, 10);
                if (total > 0) *out_total = total;
            }
        }
    }
    std::string body;
    if (ok) {
        for (;;) {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(req, &available)) {
                ok = false;
                break;
            }
            if (available == 0) break;
            std::vector<char> chunk(available);
            DWORD read = 0;
            if (!WinHttpReadData(req, chunk.data(), available, &read)) {
                ok = false;
                break;
            }
            if (read == 0) break;
            body.append(chunk.data(), read);
        }
    }
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    if (!ok) return make_error(ErrorCode::IoError, "WinHTTP range request failed");

    if (status == 206) {
        if (body.size() > size) body.resize(static_cast<size_t>(size));
        if (body.size() != static_cast<size_t>(size)) {
            return make_error(ErrorCode::OutOfBounds, "HTTP 206 returned a short range");
        }
        std::vector<std::byte> bytes(body.size());
        if (!body.empty()) std::memcpy(bytes.data(), body.data(), body.size());
        return bytes;
    }
    if (offset + size > body.size()) {
        return make_error(ErrorCode::OutOfBounds, "HTTP 200 body smaller than requested range");
    }
    if (out_total && *out_total == 0) *out_total = body.size();
    std::vector<std::byte> out(static_cast<size_t>(size));
    if (size > 0) std::memcpy(out.data(), body.data() + offset, static_cast<size_t>(size));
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
    return http_get_range_winhttp(url, offset, size, nullptr);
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
    uint64_t total = 0;
    auto probe = http_get_range_winhttp(url, 0, 1, &total);
    if (!probe) return std::unexpected(probe.error());
    if (total == 0) return make_error(ErrorCode::InvalidFormat, "HTTP content length missing");
    return total;
#endif
}

uint32_t http_range_prefetch_start(std::string_view url, uint64_t offset, uint64_t size) noexcept {
#if defined(__EMSCRIPTEN__)
    if (size == 0 || url.empty()) return 0;
    const std::string u(url);
    return static_cast<uint32_t>(ml_web_range_prefetch_start(
        u.c_str(), static_cast<double>(offset), static_cast<double>(size)));
#else
    (void)url;
    (void)offset;
    (void)size;
    return 0;
#endif
}

HttpRangePrefetchStatus http_range_prefetch_poll(uint32_t request_id,
                                                 std::vector<std::byte>& out) noexcept {
#if defined(__EMSCRIPTEN__)
    if (request_id == 0) return HttpRangePrefetchStatus::Unsupported;
    if (out.size() > 2147483647u) return HttpRangePrefetchStatus::Failed;
    const int n = ml_web_range_prefetch_poll(static_cast<int>(request_id), out.data(),
                                             static_cast<int>(out.size()));
    if (n == 0) return HttpRangePrefetchStatus::Pending;
    if (n < 0) return HttpRangePrefetchStatus::Failed;
    out.resize(static_cast<size_t>(n));
    return HttpRangePrefetchStatus::Ready;
#else
    (void)request_id;
    (void)out;
    return HttpRangePrefetchStatus::Unsupported;
#endif
}

void http_range_prefetch_cancel(uint32_t request_id) noexcept {
#if defined(__EMSCRIPTEN__)
    if (request_id != 0) ml_web_range_prefetch_cancel(static_cast<int>(request_id));
#else
    (void)request_id;
#endif
}

} // namespace moonlite
