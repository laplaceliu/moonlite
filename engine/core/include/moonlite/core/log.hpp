#pragma once

#include <cstdint>
#include <string_view>

namespace moonlite {

enum class LogLevel : uint8_t {
    Trace = 0,
    Debug,
    Info,
    Warn,
    Error,
};

using LogSink = void (*)(LogLevel level, std::string_view category, std::string_view message, void* user_data);

void set_log_sink(LogSink sink, void* user_data = nullptr) noexcept;
void set_min_log_level(LogLevel level) noexcept;
void log_message(LogLevel level, std::string_view category, std::string_view message) noexcept;

} // namespace moonlite
