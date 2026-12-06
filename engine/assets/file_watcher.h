#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace engine::assets {

// E2: Zero-dependency cross-platform polling FileWatcher for asset hot-reload
class FileWatcher {
public:
    using Callback = std::function<void(const std::string& watchKey, const std::string& physicalPath)>;

    explicit FileWatcher(float pollIntervalSec = 0.25f) noexcept
        : pollIntervalSec_(pollIntervalSec > 0.01f ? pollIntervalSec : 0.25f) {}

    void SetPollInterval(float seconds) noexcept {
        pollIntervalSec_ = (seconds > 0.01f) ? seconds : 0.01f;
    }

    void Watch(std::string_view watchKey, std::string_view physicalPath, Callback onChanged);
    void Unwatch(std::string_view watchKey);
    void Clear();

    // Polls watched paths when accumulated dt >= pollInterval (or immediately when forcePoll=true).
    // Returns number of changed files that triggered callbacks.
    uint32_t Poll(float dtSeconds, bool forcePoll = false);

    uint32_t GetWatchedCount() const noexcept { return static_cast<uint32_t>(entries_.size()); }

private:
    struct WatchEntry {
        std::string physicalPath;
        int64_t lastWriteTicks = 0;
        uint64_t lastSize = 0ull;
        bool existed = false;
        Callback callback;
    };

    static bool StatFile(const std::string& path, int64_t& outWriteTicks,
                         uint64_t& outSize) noexcept;

    float pollIntervalSec_ = 0.25f;
    float accumSec_ = 0.0f;
    std::unordered_map<std::string, WatchEntry> entries_;
};

}  // namespace engine::assets
