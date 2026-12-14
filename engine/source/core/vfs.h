#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine {

struct PakMountInfo {
    uint32_t mountId = 0u;
    std::string schemePrefix;
    std::string sourceLabel;
    int32_t priority = 0;
    uint32_t entryCount = 0u;
    uint64_t totalRawBytes = 0u;
    uint64_t totalStoredBytes = 0u;
    bool inMemory = false;
};

// E1 + E15: Thread-safe Virtual File System (res://, assets://, user:// mount points)
// with zero-dependency .xtpak priority overlay mounting, CRC32 verification, and atomic writes.
class Vfs {
public:
    using ExternalAssetReader =
        std::function<bool(std::string_view relPath, std::vector<uint8_t>& outBytes)>;

    Vfs() = default;
    ~Vfs() = default;
    Vfs(const Vfs&) = delete;
    Vfs& operator=(const Vfs&) = delete;

    void Mount(std::string_view schemePrefix, std::string_view physicalRoot);
    void Unmount(std::string_view schemePrefix);
    void SetExternalReader(std::string_view schemePrefix, ExternalAssetReader reader);

    // E15: Mount a .xtpak binary archive at schemePrefix (higher priority overrides lower priority
    // and loose physical files; TOC CRC32 verified at mount time, payload CRC32 verified per read).
    // Returns non-zero mountId on success, or 0 on failure.
    uint32_t MountPak(std::string_view pakFilePath, std::string_view schemePrefix = "assets://",
                      int32_t priority = 0, std::string* outErr = nullptr);

    // E15: Mount an in-memory .xtpak buffer (Android APK zero-extraction single-file asset loading).
    uint32_t MountPakMemory(std::vector<uint8_t> pakBytes,
                            std::string_view schemePrefix = "assets://", int32_t priority = 0,
                            std::string_view sourceLabel = "<memory.xtpak>",
                            std::string* outErr = nullptr);

    bool UnmountPak(uint32_t mountId);
    void UnmountAllPaks(std::string_view schemePrefix = {});
    std::vector<PakMountInfo> GetMountedPaks() const;
    std::vector<std::string> ListPakFiles(std::string_view schemePrefix) const;

    // Resolves virtual paths ("res://models/a.glb") or passes through physical paths
    std::string ResolvePath(std::string_view virtualPath) const;
    bool Exists(std::string_view virtualPath) const;

    bool ReadText(std::string_view virtualPath, std::string& outText) const;
    bool WriteText(std::string_view virtualPath, std::string_view content) const;
    bool ReadBinary(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const;
    bool WriteBinary(std::string_view virtualPath, std::span<const uint8_t> bytes) const;

    // E15 (ENG-C-17): Two-phase atomic persistence (write .tmp -> flush -> atomic rename)
    bool WriteTextAtomic(std::string_view virtualPath, std::string_view content,
                         std::string* outErr = nullptr) const;
    bool WriteBinaryAtomic(std::string_view virtualPath, std::span<const uint8_t> bytes,
                           std::string* outErr = nullptr) const;

private:
    struct PakMount;

    enum class PakReadStatus : uint8_t {
        NotFound = 0,
        Ok = 1,
        CorruptOrError = 2,
    };

    bool ExistsInPak(std::string_view virtualPath) const;
    PakReadStatus TryReadPak(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const;
    bool TryReadExternal(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const;
    uint32_t InstallParsedPak(std::shared_ptr<PakMount> mount);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::string> mounts_;
    std::unordered_map<std::string, ExternalAssetReader> externalReaders_;
    std::vector<std::shared_ptr<PakMount>> pakMounts_;  // Sorted descending by (priority, mountId)
    uint32_t nextPakMountId_ = 1u;
};

}  // namespace engine
