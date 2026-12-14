#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace engine::assets {

struct PakBuildStats {
    uint32_t entryCount = 0u;
    uint32_t compressedEntryCount = 0u;
    uint64_t totalRawBytes = 0u;
    uint64_t totalStoredBytes = 0u;
    uint64_t archiveTotalBytes = 0u;
};

struct PakEntrySummary {
    std::string path;
    uint64_t rawSize = 0u;
    uint64_t storedSize = 0u;
    uint32_t rawCrc32 = 0u;
    bool compressed = false;
};

struct PakVerifyReport {
    bool ok = false;
    uint32_t entryCount = 0u;
    uint32_t verifiedEntries = 0u;
    uint32_t failedEntries = 0u;
    uint64_t totalRawBytes = 0u;
    uint64_t totalStoredBytes = 0u;
    std::string firstError;
};

// E15: Zero-dependency .xtpak binary asset archive builder (ENG-C-17)
class PakBuilder {
public:
    void Clear();

    // Adds a raw in-memory entry at normalized archiveRelPath (replaces duplicate paths)
    bool AddMemory(std::string_view archiveRelPath, std::span<const uint8_t> bytes,
                   std::string* outErr = nullptr);

    // Adds a physical file from disk at archiveRelPath
    bool AddFile(std::string_view physicalPath, std::string_view archiveRelPath,
                 std::string* outErr = nullptr);

    // Recursively adds all files in physicalDir under optional archivePrefix (sorted deterministically)
    bool AddDirectory(std::string_view physicalDir, std::string_view archivePrefix = {},
                      bool recursive = true, std::string* outErr = nullptr);

    uint32_t GetPendingEntryCount() const noexcept {
        return static_cast<uint32_t>(pendingEntries_.size());
    }

    bool BuildToMemory(std::vector<uint8_t>& outPakBytes, bool compress = true,
                       PakBuildStats* outStats = nullptr, std::string* outErr = nullptr) const;

    bool BuildToFile(std::string_view outPakFilePath, bool compress = true,
                     PakBuildStats* outStats = nullptr, std::string* outErr = nullptr) const;

private:
    struct PendingEntry {
        std::string archivePath;
        std::vector<uint8_t> rawBytes;
    };
    std::vector<PendingEntry> pendingEntries_;
};

// E15: Offline & runtime .xtpak archive inspector / full CRC32 verifier (used by xtcook & tests)
class PakInspector {
public:
    static bool ListPakFile(std::string_view pakFilePath,
                            std::vector<PakEntrySummary>& outEntries,
                            std::string* outErr = nullptr);

    static bool VerifyPakFile(std::string_view pakFilePath, PakVerifyReport& outReport,
                              std::string* outErr = nullptr);
};

}  // namespace engine::assets
