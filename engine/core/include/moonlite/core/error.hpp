#pragma once

#include <cstdint>
#include <expected>
#include <string_view>

namespace moonlite {

enum class ErrorCode : uint32_t {
    Ok = 0,
    InvalidArgument,
    OutOfMemory,
    OutOfBounds,
    NotFound,
    AlreadyExists,
    InvalidFormat,
    UnsupportedVersion,
    ScriptCompileError,
    ScriptRuntimeError,
    ScriptTimeout,
    ScriptMemoryLimit,
    DeviceLost,
    ResourceDestroyed,
    IoError,
    InternalError,
};

struct Error {
    ErrorCode code{ErrorCode::InternalError};
    std::string_view message{};

    constexpr bool operator==(const Error&) const noexcept = default;
};

template <typename T>
using Result = std::expected<T, Error>;

using VoidResult = std::expected<void, Error>;

constexpr std::unexpected<Error> make_error(ErrorCode code, std::string_view msg) noexcept {
    return std::unexpected<Error>(Error{code, msg});
}

} // namespace moonlite
