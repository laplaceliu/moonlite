#pragma once

#include "moonlite/core/error.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace moonlite {

// Fetches a byte range [offset, offset + size) from a URL.
// - Browser (Emscripten): HTTP(S) via XMLHttpRequest with a Range header (sync fallback).
// - Desktop POSIX: file:// (or plain path), HTTP://, and HTTPS:// when OpenSSL is available.
// - Desktop Windows: file:// / plain paths and HTTP(S):// via WinHTTP.
Result<std::vector<std::byte>> http_range_fetch(std::string_view url, uint64_t offset,
                                                 uint64_t size) noexcept;

// Returns the total resource length (Content-Range / Content-Length / file size).
Result<uint64_t> http_range_total_size(std::string_view url) noexcept;

enum class HttpRangePrefetchStatus : uint8_t {
    Pending = 0,
    Ready,
    Failed,
    Unsupported,
};

// Non-blocking browser HTTP Range fetch backed by fetch()/Promises (used by TaskGraph chunk
// streaming). Native builds report Unsupported; callers fall back to http_range_fetch().
uint32_t http_range_prefetch_start(std::string_view url, uint64_t offset, uint64_t size) noexcept;
HttpRangePrefetchStatus http_range_prefetch_poll(uint32_t request_id,
                                                 std::vector<std::byte>& out) noexcept;
void http_range_prefetch_cancel(uint32_t request_id) noexcept;

} // namespace moonlite
