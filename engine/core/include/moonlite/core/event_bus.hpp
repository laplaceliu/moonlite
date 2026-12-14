#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace moonlite {

// RTTI-free, exception-free, double-buffered EventBus for decoupling Engine Subsystems & Gameplay.
class EventBus {
public:
    using SubscriptionId = uint64_t;

    template <typename EventT>
    SubscriptionId subscribe(std::function<void(const EventT&)> handler) noexcept {
        auto& ch = get_channel<EventT>();
        const SubscriptionId id = ++next_sub_id_;
        ch.handlers.push_back({id, std::move(handler)});
        return id;
    }

    template <typename EventT>
    void unsubscribe(SubscriptionId id) noexcept {
        auto& ch = get_channel<EventT>();
        for (size_t i = 0; i < ch.handlers.size(); ++i) {
            if (ch.handlers[i].first == id) {
                ch.handlers.erase(ch.handlers.begin() + static_cast<ptrdiff_t>(i));
                return;
            }
        }
    }

    template <typename EventT>
    void publish(EventT ev) noexcept {
        get_channel<EventT>().queued.push_back(std::move(ev));
    }

    void dispatch_all() noexcept {
        for (auto& ch : channels_) {
            if (ch) ch->dispatch();
        }
    }

    void clear_all() noexcept {
        for (auto& ch : channels_) {
            if (ch) ch->clear_queue();
        }
    }

private:
    struct IChannel {
        virtual ~IChannel() noexcept = default;
        virtual void dispatch() noexcept = 0;
        virtual void clear_queue() noexcept = 0;
    };

    template <typename EventT>
    struct Channel final : IChannel {
        std::vector<std::pair<SubscriptionId, std::function<void(const EventT&)>>> handlers;
        std::vector<EventT> queued;
        std::vector<EventT> active;

        void dispatch() noexcept override {
            if (queued.empty()) return;
            active.clear();
            active.swap(queued);
            for (const auto& ev : active) {
                for (const auto& [_, fn] : handlers) {
                    if (fn) fn(ev);
                }
            }
            active.clear();
        }

        void clear_queue() noexcept override { queued.clear(); }
    };

    static size_t next_type_id() noexcept {
        static size_t counter = 0;
        return counter++;
    }

    template <typename EventT>
    static size_t event_type_id() noexcept {
        static const size_t id = next_type_id();
        return id;
    }

    template <typename EventT>
    Channel<EventT>& get_channel() noexcept {
        const size_t tid = event_type_id<EventT>();
        if (tid >= channels_.size()) {
            channels_.resize(tid + 1);
        }
        if (!channels_[tid]) {
            channels_[tid] = std::make_unique<Channel<EventT>>();
        }
        return *static_cast<Channel<EventT>*>(channels_[tid].get());
    }

    std::vector<std::unique_ptr<IChannel>> channels_;
    SubscriptionId next_sub_id_{0};
};

} // namespace moonlite
