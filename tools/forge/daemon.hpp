#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::forge {

// Minimal resident Forge daemon speaking JSON-RPC 2.0 (Content-Length framed stdio).
// Owns file watchers, shader compilation, glTF import, type generation and publishing.
class DaemonServer {
public:
    using NotificationFn = std::function<void(std::string_view)>;

    explicit DaemonServer(std::string default_workspace = {});
    ~DaemonServer();

    DaemonServer(const DaemonServer&) = delete;
    DaemonServer& operator=(const DaemonServer&) = delete;

    // Sets a callback invoked from watcher threads for server->client notifications.
    // When unset, notifications are queued for drain_notifications().
    void set_notification_callback(NotificationFn cb);

    // Handles one JSON-RPC request body (without Content-Length framing). Returns the JSON
    // response body, or an empty string for notifications.
    std::string handle_json(std::string_view json);

    std::vector<std::string> drain_notifications();
    bool shutdown_requested() const noexcept { return shutdown_; }

    static std::string frame(std::string_view json_body);
    static bool unframe_one(std::string_view input, size_t& consumed, std::string& body);

private:
    struct WatcherState;

    void emit_notification(std::string json);
    std::string start_watch(const std::string& root, std::vector<std::string> patterns);
    bool stop_watch(uint32_t watch_id);

    std::string default_workspace_;
    std::atomic<bool> shutdown_{false};
    std::mutex notify_mutex_;
    NotificationFn notification_cb_;
    std::vector<std::string> notifications_;

    std::mutex watchers_mutex_;
    std::unordered_map<uint32_t, std::shared_ptr<WatcherState>> watchers_;
    std::atomic<uint32_t> next_watch_id_{1};
};

// Runs the daemon over Content-Length framed stdin/stdout until EOF or `daemon.shutdown`.
int run_stdio_daemon(std::string default_workspace = {});

} // namespace moonlite::forge
