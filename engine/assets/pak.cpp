#include "engine/assets/pak.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

#include "engine/core/pak_format.h"
#include "engine/core/vfs.h"

namespace engine::assets {

namespace {

bool ReadPhysicalFile(const std::filesystem::path& path, std::vector<uint8_t>& outBytes,
                      std::string* outErr) {
    std::ifstream ifs(path, std::ios::in | std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        if (outErr) *outErr = "Failed to open input file: " + path.string();
        return false;
    }
    const auto sz = ifs.tellg();
    if (sz < 0) {
        if (outErr) *outErr = "Failed to query file size: " + path.string();
        return false;
    }
    outBytes.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (sz > 0) {
        ifs.read(reinterpret_cast<char*>(outBytes.data()), sz);
        if (!ifs.good() && !ifs.eof()) {
            if (outErr) *outErr = "Failed reading file: " + path.string();
            return false;
        }
    }
    return true;
}

}  // namespace

void PakBuilder::Clear() { pendingEntries_.clear(); }

bool PakBuilder::AddMemory(std::string_view archiveRelPath, std::span<const uint8_t> bytes,
                           std::string* outErr) {
    const std::string norm = pak_fmt::NormalizeArchivePath(archiveRelPath);
    if (norm.empty()) {
        if (outErr) *outErr = "Archive entry path cannot be empty";
        return false;
    }
    for (auto& existing : pendingEntries_) {
        if (existing.archivePath == norm) {
            existing.rawBytes.assign(bytes.begin(), bytes.end());
            return true;
        }
    }
    PendingEntry e{};
    e.archivePath = norm;
    e.rawBytes.assign(bytes.begin(), bytes.end());
    pendingEntries_.push_back(std::move(e));
    return true;
}

bool PakBuilder::AddFile(std::string_view physicalPath, std::string_view archiveRelPath,
                         std::string* outErr) {
    std::vector<uint8_t> raw;
    if (!ReadPhysicalFile(std::filesystem::path(physicalPath), raw, outErr)) {
        return false;
    }
    return AddMemory(archiveRelPath, raw, outErr);
}

bool PakBuilder::AddDirectory(std::string_view physicalDir, std::string_view archivePrefix,
                              bool recursive, std::string* outErr) {
    const std::filesystem::path root(physicalDir);
    std::error_code ec;
    if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) {
        if (outErr) *outErr = "Input directory does not exist: " + root.string();
        return false;
    }

    const std::string normPrefix = pak_fmt::NormalizeArchivePath(archivePrefix);
    std::vector<std::filesystem::path> files;

    if (recursive) {
        for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file(ec)) {
                files.push_back(it->path());
            }
        }
    } else {
        for (auto it = std::filesystem::directory_iterator(root, ec);
             !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file(ec)) {
                files.push_back(it->path());
            }
        }
    }
    if (ec) {
        if (outErr) *outErr = "Directory traversal failed: " + ec.message();
        return false;
    }

    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
        const auto rel = std::filesystem::relative(f, root, ec);
        if (ec) {
            if (outErr) *outErr = "Failed to compute relative path: " + ec.message();
            return false;
        }
        std::string arcPath = pak_fmt::NormalizeArchivePath(rel.generic_string());
        if (!normPrefix.empty()) {
            arcPath = normPrefix + "/" + arcPath;
        }
        if (!AddFile(f.string(), arcPath, outErr)) {
            return false;
        }
    }
    return true;
}

bool PakBuilder::BuildToMemory(std::vector<uint8_t>& outPakBytes, bool compress,
                               PakBuildStats* outStats, std::string* outErr) const {
    outPakBytes.clear();

    // Sort deterministically by normalized archive path for bit-reproducible .xtpak output
    std::vector<const PendingEntry*> sorted;
    sorted.reserve(pendingEntries_.size());
    for (const auto& e : pendingEntries_) {
        sorted.push_back(&e);
    }
    std::sort(sorted.begin(), sorted.end(), [](const PendingEntry* a, const PendingEntry* b) {
        return a->archivePath < b->archivePath;
    });

    PakBuildStats stats{};
    stats.entryCount = static_cast<uint32_t>(sorted.size());

    // Reserve header placeholder at offset 0
    outPakBytes.resize(pak_fmt::kPakHeaderSize, 0u);

    std::vector<pak_fmt::PakEntryRecord> records;
    records.reserve(sorted.size());
    std::string stringTable;

    std::vector<uint8_t> compBuf;
    for (const PendingEntry* entry : sorted) {
        // Align each entry payload to 8 bytes for fast sequential reads
        while ((outPakBytes.size() & 7u) != 0u) {
            outPakBytes.push_back(0u);
        }

        const uint64_t dataOffset = static_cast<uint64_t>(outPakBytes.size());
        const uint64_t rawSize = static_cast<uint64_t>(entry->rawBytes.size());
        const uint32_t rawCrc = pak_fmt::ComputeCrc32(entry->rawBytes);

        pak_fmt::CompressionMethod method = pak_fmt::CompressionMethod::None;
        std::span<const uint8_t> payloadSpan(entry->rawBytes.data(), entry->rawBytes.size());

        if (compress && entry->rawBytes.size() >= 32u) {
            if (pak_fmt::CompressFastLz(entry->rawBytes, compBuf) &&
                compBuf.size() + 4u < entry->rawBytes.size()) {
                method = pak_fmt::CompressionMethod::FastLz;
                payloadSpan = std::span<const uint8_t>(compBuf.data(), compBuf.size());
                ++stats.compressedEntryCount;
            }
        }

        outPakBytes.insert(outPakBytes.end(), payloadSpan.begin(), payloadSpan.end());

        pak_fmt::PakEntryRecord rec{};
        rec.pathHash = pak_fmt::HashPath64(entry->archivePath);
        rec.dataOffset = dataOffset;
        rec.rawSize = rawSize;
        rec.storedSize = static_cast<uint64_t>(payloadSpan.size());
        rec.rawCrc32 = rawCrc;
        rec.compression = static_cast<uint32_t>(method);
        rec.pathOffset = static_cast<uint32_t>(stringTable.size());
        rec.pathLength = static_cast<uint32_t>(entry->archivePath.size());
        stringTable.append(entry->archivePath);

        stats.totalRawBytes += rec.rawSize;
        stats.totalStoredBytes += rec.storedSize;
        records.push_back(rec);
    }

    while ((outPakBytes.size() & 7u) != 0u) {
        outPakBytes.push_back(0u);
    }
    const uint64_t tocOffset = static_cast<uint64_t>(outPakBytes.size());

    // Build contiguous TOC buffer (entries table + string table) & compute TOC CRC32
    std::vector<uint8_t> tocBytes;
    tocBytes.resize(records.size() * pak_fmt::kPakEntrySize + stringTable.size());
    for (size_t i = 0u; i < records.size(); ++i) {
        pak_fmt::EncodeEntry(records[i], tocBytes.data() + i * pak_fmt::kPakEntrySize);
    }
    if (!stringTable.empty()) {
        std::memcpy(tocBytes.data() + records.size() * pak_fmt::kPakEntrySize, stringTable.data(),
                    stringTable.size());
    }

    const uint32_t tocCrc = pak_fmt::ComputeCrc32(tocBytes);
    outPakBytes.insert(outPakBytes.end(), tocBytes.begin(), tocBytes.end());

    pak_fmt::PakHeader hdr{};
    hdr.version = pak_fmt::kPakVersion;
    hdr.flags = 0u;
    hdr.entryCount = static_cast<uint32_t>(records.size());
    hdr.tocCrc32 = tocCrc;
    hdr.tocOffset = tocOffset;
    pak_fmt::EncodeHeader(hdr, outPakBytes.data());

    stats.archiveTotalBytes = static_cast<uint64_t>(outPakBytes.size());
    if (outStats) *outStats = stats;
    (void)outErr;
    return true;
}

bool PakBuilder::BuildToFile(std::string_view outPakFilePath, bool compress,
                             PakBuildStats* outStats, std::string* outErr) const {
    std::vector<uint8_t> bytes;
    if (!BuildToMemory(bytes, compress, outStats, outErr)) {
        return false;
    }
    Vfs localVfs;
    return localVfs.WriteBinaryAtomic(outPakFilePath, bytes, outErr);
}

bool PakInspector::ListPakFile(std::string_view pakFilePath,
                               std::vector<PakEntrySummary>& outEntries, std::string* outErr) {
    outEntries.clear();
    std::vector<uint8_t> fileBytes;
    if (!ReadPhysicalFile(std::filesystem::path(pakFilePath), fileBytes, outErr)) {
        return false;
    }
    pak_fmt::PakHeader hdr{};
    if (!pak_fmt::DecodeHeader(fileBytes, hdr)) {
        if (outErr) *outErr = "Invalid .xtpak header";
        return false;
    }
    if (hdr.tocOffset < pak_fmt::kPakHeaderSize || hdr.tocOffset > fileBytes.size()) {
        if (outErr) *outErr = "Invalid .xtpak TOC offset";
        return false;
    }
    const std::span<const uint8_t> tocSpan(fileBytes.data() + hdr.tocOffset,
                                           fileBytes.size() - static_cast<size_t>(hdr.tocOffset));
    if (pak_fmt::ComputeCrc32(tocSpan) != hdr.tocCrc32) {
        if (outErr) *outErr = "TOC CRC32 verification failed";
        return false;
    }
    const size_t minEntriesBytes = static_cast<size_t>(hdr.entryCount) * pak_fmt::kPakEntrySize;
    if (tocSpan.size() < minEntriesBytes) {
        if (outErr) *outErr = "Truncated .xtpak TOC";
        return false;
    }
    const size_t strTableSize = tocSpan.size() - minEntriesBytes;
    outEntries.reserve(hdr.entryCount);
    for (uint32_t i = 0u; i < hdr.entryCount; ++i) {
        pak_fmt::PakEntryRecord rec{};
        pak_fmt::DecodeEntry(tocSpan.data() + i * pak_fmt::kPakEntrySize, rec);
        if (static_cast<size_t>(rec.pathOffset) + rec.pathLength > strTableSize) {
            if (outErr) *outErr = "Corrupt entry path offset";
            return false;
        }
        PakEntrySummary s{};
        s.path.assign(reinterpret_cast<const char*>(tocSpan.data() + minEntriesBytes + rec.pathOffset),
                      rec.pathLength);
        s.rawSize = rec.rawSize;
        s.storedSize = rec.storedSize;
        s.rawCrc32 = rec.rawCrc32;
        s.compressed = (rec.compression == static_cast<uint32_t>(pak_fmt::CompressionMethod::FastLz));
        outEntries.push_back(std::move(s));
    }
    return true;
}

bool PakInspector::VerifyPakFile(std::string_view pakFilePath, PakVerifyReport& outReport,
                                 std::string* outErr) {
    outReport = {};
    std::vector<PakEntrySummary> entries;
    std::string listErr;
    if (!ListPakFile(pakFilePath, entries, &listErr)) {
        outReport.ok = false;
        outReport.firstError = listErr;
        if (outErr) *outErr = listErr;
        return false;
    }

    Vfs vfs;
    std::string mountErr;
    if (vfs.MountPak(pakFilePath, "verify://", 10, &mountErr) == 0u) {
        outReport.ok = false;
        outReport.firstError = mountErr;
        if (outErr) *outErr = mountErr;
        return false;
    }

    outReport.entryCount = static_cast<uint32_t>(entries.size());
    std::vector<uint8_t> decoded;
    for (const auto& e : entries) {
        outReport.totalRawBytes += e.rawSize;
        outReport.totalStoredBytes += e.storedSize;
        if (vfs.ReadBinary("verify://" + e.path, decoded) && decoded.size() == e.rawSize &&
            pak_fmt::ComputeCrc32(decoded) == e.rawCrc32) {
            ++outReport.verifiedEntries;
        } else {
            ++outReport.failedEntries;
            if (outReport.firstError.empty()) {
                outReport.firstError = "Payload CRC32/decompress failed for entry: " + e.path;
            }
        }
    }

    outReport.ok = (outReport.failedEntries == 0u);
    if (!outReport.ok && outErr) {
        *outErr = outReport.firstError;
    }
    return outReport.ok;
}

}  // namespace engine::assets
