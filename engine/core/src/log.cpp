#include "moonlite/core/log.hpp"

#include <atomic>
#include <cstdio>

namespace moonlite {

namespace {
std::atomic<LogSink> g_sink{nullptr};
std::atomic<void*> g_user_data{nullptr};
std::atomic<LogLevel> g_min_level{LogLevel::Info};

const char* level_str(LogLevel l) noexcept {
    switch (l) {
    case LogLevel::Trace: return "TRACE";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}
} // namespace

void set_log_sink(LogSink sink, void* user_data) noexcept {
    g_user_data.store(user_data, std::memory_order_release);
    g_sink.store(sink, std::memory_order_release);
}

void set_min_log_level(LogLevel level) noexcept {
    g_min_level.store(level, std::memory_order_release);
}

void log_message(LogLevel level, std::string_view category, std::string_view message) noexcept {
    if (static_cast<uint8_t>(level) < static_cast<uint8_t>(g_min_level.load(std::memory_order_acquire))) {
        return;
    }
    if (auto sink = g_sink.load(std::memory_order_acquire)) {
        sink(level, category, message, g_user_data.load(std::memory_order_acquire));
        return;
    }
    std::fprintf(stderr, "[MoonLite][%s][%.*s] %.*s\n",
                 level_str(level),
                 static_cast<int>(category.size()), category.data(),
                 static_cast<int>(message.size()), message.data());
}

} // namespace moonlite
