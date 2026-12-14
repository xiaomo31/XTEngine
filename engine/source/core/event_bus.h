#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <typeindex>
#include <unordered_map>
#include <vector>

namespace engine {

// E1: Type-safe synchronous + deferred EventBus (zero external dependencies)
class EventBus {
public:
    using SubscriptionId = uint64_t;

    template <typename EventT>
    SubscriptionId Subscribe(std::function<void(const EventT&)> handler) {
        auto& bucket = GetOrCreateBucket<EventT>();
        const SubscriptionId id = nextId_++;
        bucket.handlers.push_back({id, std::move(handler)});
        return id;
    }

    template <typename EventT>
    void Unsubscribe(SubscriptionId id) {
        auto it = buckets_.find(std::type_index(typeid(EventT)));
        if (it == buckets_.end()) return;
        auto* bucket = static_cast<TypedBucket<EventT>*>(it->second.get());
        auto& vec = bucket->handlers;
        vec.erase(std::remove_if(vec.begin(), vec.end(),
                                 [id](const auto& entry) { return entry.id == id; }),
                  vec.end());
    }

    template <typename EventT>
    void Publish(const EventT& ev) const {
        auto it = buckets_.find(std::type_index(typeid(EventT)));
        if (it == buckets_.end()) return;
        const auto* bucket = static_cast<const TypedBucket<EventT>*>(it->second.get());
        // Copy snapshot so handlers can safely subscribe/unsubscribe during dispatch
        auto snapshot = bucket->handlers;
        for (const auto& entry : snapshot) {
            if (entry.fn) entry.fn(ev);
        }
    }

    template <typename EventT>
    void Enqueue(EventT ev) {
        auto& bucket = GetOrCreateBucket<EventT>();
        bucket.queued.push_back(std::move(ev));
    }

    void Flush() {
        for (auto& [_, base] : buckets_) {
            base->Flush();
        }
    }

    void Clear() { buckets_.clear(); }

private:
    struct BucketBase {
        virtual ~BucketBase() = default;
        virtual void Flush() = 0;
    };

    template <typename EventT>
    struct TypedBucket final : BucketBase {
        struct Entry {
            SubscriptionId id = 0;
            std::function<void(const EventT&)> fn;
        };
        std::vector<Entry> handlers;
        std::vector<EventT> queued;

        void Flush() override {
            if (queued.empty()) return;
            std::vector<EventT> pending;
            pending.swap(queued);
            auto snapshot = handlers;
            for (const auto& ev : pending) {
                for (const auto& entry : snapshot) {
                    if (entry.fn) entry.fn(ev);
                }
            }
        }
    };

    template <typename EventT>
    TypedBucket<EventT>& GetOrCreateBucket() {
        const std::type_index key(typeid(EventT));
        auto it = buckets_.find(key);
        if (it == buckets_.end()) {
            auto ptr = std::make_unique<TypedBucket<EventT>>();
            auto* raw = ptr.get();
            buckets_.emplace(key, std::move(ptr));
            return *raw;
        }
        return *static_cast<TypedBucket<EventT>*>(it->second.get());
    }

    SubscriptionId nextId_ = 1;
    std::unordered_map<std::type_index, std::unique_ptr<BucketBase>> buckets_;
};

}  // namespace engine
