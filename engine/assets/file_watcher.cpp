#include "engine/assets/file_watcher.h"

#include <chrono>
#include <filesystem>
#include <vector>

namespace engine::assets {

bool FileWatcher::StatFile(const std::string& path, int64_t& outWriteTicks,
                           uint64_t& outSize) noexcept {
    std::error_code ec;
    const auto ftime = std::filesystem::last_write_time(path, ec);
    if (ec) return false;
    const auto fsize = std::filesystem::file_size(path, ec);
    if (ec) return false;
    outWriteTicks = static_cast<int64_t>(ftime.time_since_epoch().count());
    outSize = static_cast<uint64_t>(fsize);
    return true;
}

void FileWatcher::Watch(std::string_view watchKey, std::string_view physicalPath,
                        Callback onChanged) {
    WatchEntry entry{};
    entry.physicalPath = std::string(physicalPath);
    entry.existed = StatFile(entry.physicalPath, entry.lastWriteTicks, entry.lastSize);
    entry.callback = std::move(onChanged);
    entries_[std::string(watchKey)] = std::move(entry);
}

void FileWatcher::Unwatch(std::string_view watchKey) {
    entries_.erase(std::string(watchKey));
}

void FileWatcher::Clear() {
    entries_.clear();
    accumSec_ = 0.0f;
}

uint32_t FileWatcher::Poll(float dtSeconds, bool forcePoll) {
    if (entries_.empty()) return 0u;
    accumSec_ += (dtSeconds > 0.0f ? dtSeconds : 0.0f);
    if (!forcePoll && accumSec_ < pollIntervalSec_) {
        return 0u;
    }
    accumSec_ = 0.0f;

    struct Trigger {
        std::string key;
        std::string path;
        Callback cb;
    };
    std::vector<Trigger> triggers;

    for (auto& [key, entry] : entries_) {
        int64_t curTicks = 0;
        uint64_t curSize = 0ull;
        const bool existsNow = StatFile(entry.physicalPath, curTicks, curSize);
        if (!existsNow) {
            entry.existed = false;
            continue;
        }
        const bool changed = !entry.existed || curTicks != entry.lastWriteTicks ||
                             curSize != entry.lastSize;
        if (changed) {
            entry.existed = true;
            entry.lastWriteTicks = curTicks;
            entry.lastSize = curSize;
            if (entry.callback) {
                triggers.push_back({key, entry.physicalPath, entry.callback});
            }
        }
    }

    for (const auto& t : triggers) {
        t.cb(t.key, t.path);
    }
    return static_cast<uint32_t>(triggers.size());
}

}  // namespace engine::assets
