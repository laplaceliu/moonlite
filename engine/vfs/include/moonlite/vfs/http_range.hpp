#pragma once

#include "moonlite/core/error.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace moonlite {

// Fetches a byte range [offset, offset + size) from a URL.
// - Browser (Emscripten): HTTP(S) via XMLHttpRequest with a Range header.
// - Desktop POSIX: file:// (or plain path) and HTTP:// via a minimal HTTP/1.x client.
// - Desktop Windows: file:// / plain paths (HTTP is browser-only).
Result<std::vector<std::byte>> http_range_fetch(std::string_view url, uint64_t offset,
                                                 uint64_t size) noexcept;

// Returns the total resource length (Content-Range / Content-Length / file size).
Result<uint64_t> http_range_total_size(std::string_view url) noexcept;

} // namespace moonlite
