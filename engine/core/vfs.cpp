#include "engine/core/vfs.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_set>

#include "engine/core/pak_format.h"

namespace engine {

struct Vfs::PakMount {
    uint32_t mountId = 0u;
    std::string schemePrefix;
    std::string sourceLabel;
    std::string filePath;  // Empty when inMemory == true
    int32_t priority = 0;
    bool inMemory = false;
    uint64_t totalRawBytes = 0u;
    uint64_t totalStoredBytes = 0u;
    std::vector<uint8_t> memoryBytes;

    struct IndexedEntry {
        pak_fmt::PakEntryRecord rec{};
        std::string path;
    };
    std::vector<IndexedEntry> entries;
    // Fast lookup: pathHash -> index into entries (collisions resolved linearly via exact path)
    std::unordered_map<uint64_t, std::vector<uint32_t>> hashToIndices;

    const IndexedEntry* FindEntry(std::string_view normalizedRelPath) const {
        const uint64_t h = pak_fmt::HashPath64(normalizedRelPath);
        auto it = hashToIndices.find(h);
        if (it == hashToIndices.end()) return nullptr;
        for (uint32_t idx : it->second) {
            if (entries[idx].path == normalizedRelPath) {
                return &entries[idx];
            }
        }
        return nullptr;
    }

    static bool ParseToc(
        std::span<const uint8_t> headerBytes, uint64_t totalFileSize,
        const std::function<bool(uint64_t offset, size_t len, std::vector<uint8_t>& dst)>&
            readSlice,
        PakMount& outMount, std::string* outErr);

    static bool DecodeEntryPayload(const PakMount& mount, const pak_fmt::PakEntryRecord& rec,
                                   std::vector<uint8_t>& outBytes);
};

bool Vfs::PakMount::ParseToc(
    std::span<const uint8_t> headerBytes, uint64_t totalFileSize,
    const std::function<bool(uint64_t offset, size_t len, std::vector<uint8_t>& dst)>& readSlice,
    PakMount& outMount, std::string* outErr) {
    pak_fmt::PakHeader hdr{};
    if (!pak_fmt::DecodeHeader(headerBytes, hdr)) {
        if (outErr) *outErr = "Invalid .xtpak header magic or unsupported version";
        return false;
    }
    if (hdr.tocOffset < pak_fmt::kPakHeaderSize || hdr.tocOffset > totalFileSize) {
        if (outErr) *outErr = "Corrupt .xtpak TOC offset out of bounds";
        return false;
    }
    const uint64_t tocByteSize = totalFileSize - hdr.tocOffset;
    const uint64_t minEntryBytes = static_cast<uint64_t>(hdr.entryCount) * pak_fmt::kPakEntrySize;
    if (tocByteSize < minEntryBytes || tocByteSize > 128ull * 1024ull * 1024ull) {
        if (outErr) *outErr = "Corrupt .xtpak TOC size";
        return false;
    }

    std::vector<uint8_t> tocBytes;
    if (!readSlice(hdr.tocOffset, static_cast<size_t>(tocByteSize), tocBytes) ||
        tocBytes.size() != static_cast<size_t>(tocByteSize)) {
        if (outErr) *outErr = "Failed to read .xtpak TOC";
        return false;
    }

    const uint32_t actualTocCrc = pak_fmt::ComputeCrc32(tocBytes);
    if (actualTocCrc != hdr.tocCrc32) {
        if (outErr) *outErr = "TOC CRC32 mismatch (corrupt .xtpak archive)";
        return false;
    }

    const uint64_t strTableOffset = minEntryBytes;
    const uint64_t strTableSize = tocByteSize - strTableOffset;

    outMount.entries.clear();
    outMount.entries.reserve(hdr.entryCount);
    outMount.hashToIndices.clear();
    outMount.hashToIndices.reserve(hdr.entryCount);
    outMount.totalRawBytes = 0u;
    outMount.totalStoredBytes = 0u;

    for (uint32_t i = 0u; i < hdr.entryCount; ++i) {
        pak_fmt::PakEntryRecord rec{};
        pak_fmt::DecodeEntry(tocBytes.data() + static_cast<size_t>(i) * pak_fmt::kPakEntrySize, rec);

        if (static_cast<uint64_t>(rec.pathOffset) + rec.pathLength > strTableSize) {
            if (outErr) *outErr = "Corrupt .xtpak entry path bounds";
            return false;
        }
        if (rec.dataOffset < pak_fmt::kPakHeaderSize || rec.dataOffset + rec.storedSize > hdr.tocOffset) {
            if (outErr) *outErr = "Corrupt .xtpak entry payload bounds";
            return false;
        }
        if (rec.compression != static_cast<uint32_t>(pak_fmt::CompressionMethod::None) &&
            rec.compression != static_cast<uint32_t>(pak_fmt::CompressionMethod::FastLz)) {
            if (outErr) *outErr = "Unsupported .xtpak compression method";
            return false;
        }

        const char* pathPtr =
            reinterpret_cast<const char*>(tocBytes.data() + strTableOffset + rec.pathOffset);
        std::string pathStr(pathPtr, rec.pathLength);
        const uint64_t expectedHash = pak_fmt::HashPath64(pathStr);
        if (expectedHash != rec.pathHash) {
            if (outErr) *outErr = "Corrupt .xtpak entry path hash";
            return false;
        }

        outMount.totalRawBytes += rec.rawSize;
        outMount.totalStoredBytes += rec.storedSize;
        const uint32_t idx = static_cast<uint32_t>(outMount.entries.size());
        outMount.entries.push_back({rec, std::move(pathStr)});
        outMount.hashToIndices[rec.pathHash].push_back(idx);
    }

    return true;
}

bool Vfs::PakMount::DecodeEntryPayload(const PakMount& mount, const pak_fmt::PakEntryRecord& rec,
                                       std::vector<uint8_t>& outBytes) {
    std::vector<uint8_t> storedBuf;
    std::span<const uint8_t> storedSpan;

    if (mount.inMemory) {
        if (rec.dataOffset + rec.storedSize > mount.memoryBytes.size()) return false;
        storedSpan = std::span<const uint8_t>(mount.memoryBytes.data() + rec.dataOffset,
                                              static_cast<size_t>(rec.storedSize));
    } else {
        std::ifstream ifs(mount.filePath, std::ios::in | std::ios::binary);
        if (!ifs.is_open()) return false;
        ifs.seekg(static_cast<std::streamoff>(rec.dataOffset), std::ios::beg);
        if (!ifs.good()) return false;
        storedBuf.resize(static_cast<size_t>(rec.storedSize));
        if (rec.storedSize > 0u) {
            ifs.read(reinterpret_cast<char*>(storedBuf.data()),
                     static_cast<std::streamsize>(rec.storedSize));
            if (static_cast<uint64_t>(ifs.gcount()) != rec.storedSize) return false;
        }
        storedSpan = storedBuf;
    }

    if (rec.compression == static_cast<uint32_t>(pak_fmt::CompressionMethod::None)) {
        if (rec.storedSize != rec.rawSize) return false;
        outBytes.assign(storedSpan.begin(), storedSpan.end());
    } else if (rec.compression == static_cast<uint32_t>(pak_fmt::CompressionMethod::FastLz)) {
        if (!pak_fmt::DecompressFastLz(storedSpan, static_cast<size_t>(rec.rawSize), outBytes)) {
            outBytes.clear();
            return false;
        }
    } else {
        return false;
    }

    const uint32_t actualCrc = pak_fmt::ComputeCrc32(outBytes);
    if (actualCrc != rec.rawCrc32) {
        outBytes.clear();
        return false;
    }
    return true;
}

void Vfs::Mount(std::string_view schemePrefix, std::string_view physicalRoot) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string key(schemePrefix);
    std::string root(physicalRoot);
    while (!root.empty() && (root.back() == '/' || root.back() == '\\')) {
        root.pop_back();
    }
    mounts_[std::move(key)] = std::move(root);
}

void Vfs::Unmount(std::string_view schemePrefix) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string key(schemePrefix);
    mounts_.erase(key);
    externalReaders_.erase(key);
    pakMounts_.erase(std::remove_if(pakMounts_.begin(), pakMounts_.end(),
                                    [&](const std::shared_ptr<PakMount>& m) {
                                        return m && m->schemePrefix == key;
                                    }),
                     pakMounts_.end());
}

void Vfs::SetExternalReader(std::string_view schemePrefix, ExternalAssetReader reader) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (reader) {
        externalReaders_[std::string(schemePrefix)] = std::move(reader);
    } else {
        externalReaders_.erase(std::string(schemePrefix));
    }
}

uint32_t Vfs::InstallParsedPak(std::shared_ptr<PakMount> mount) {
    std::lock_guard<std::mutex> lock(mutex_);
    mount->mountId = nextPakMountId_++;
    const uint32_t id = mount->mountId;
    pakMounts_.push_back(std::move(mount));
    std::stable_sort(pakMounts_.begin(), pakMounts_.end(),
                     [](const std::shared_ptr<PakMount>& a, const std::shared_ptr<PakMount>& b) {
                         if (a->priority != b->priority) return a->priority > b->priority;
                         return a->mountId > b->mountId;
                     });
    return id;
}

uint32_t Vfs::MountPak(std::string_view pakFilePath, std::string_view schemePrefix,
                       int32_t priority, std::string* outErr) {
    const std::string resolvedPak = ResolvePath(pakFilePath);
    std::ifstream ifs(resolvedPak, std::ios::in | std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        if (outErr) *outErr = "Failed to open .xtpak file: " + resolvedPak;
        return 0u;
    }
    const auto endPos = ifs.tellg();
    if (endPos < static_cast<std::streamoff>(pak_fmt::kPakHeaderSize)) {
        if (outErr) *outErr = "File too small to be a valid .xtpak archive";
        return 0u;
    }
    const uint64_t fileSize = static_cast<uint64_t>(endPos);
    std::array<uint8_t, pak_fmt::kPakHeaderSize> headerBuf{};
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(headerBuf.data()),
             static_cast<std::streamsize>(headerBuf.size()));
    if (!ifs.good()) {
        if (outErr) *outErr = "Failed to read .xtpak header";
        return 0u;
    }

    auto mount = std::make_shared<PakMount>();
    mount->schemePrefix = std::string(schemePrefix);
    mount->sourceLabel = resolvedPak;
    mount->filePath = resolvedPak;
    mount->priority = priority;
    mount->inMemory = false;

    auto readSlice = [&ifs](uint64_t off, size_t len, std::vector<uint8_t>& dst) -> bool {
        ifs.clear();
        ifs.seekg(static_cast<std::streamoff>(off), std::ios::beg);
        if (!ifs.good()) return false;
        dst.resize(len);
        if (len > 0u) {
            ifs.read(reinterpret_cast<char*>(dst.data()), static_cast<std::streamsize>(len));
            if (static_cast<size_t>(ifs.gcount()) != len) return false;
        }
        return true;
    };

    if (!PakMount::ParseToc(headerBuf, fileSize, readSlice, *mount, outErr)) {
        return 0u;
    }
    return InstallParsedPak(std::move(mount));
}

uint32_t Vfs::MountPakMemory(std::vector<uint8_t> pakBytes, std::string_view schemePrefix,
                             int32_t priority, std::string_view sourceLabel, std::string* outErr) {
    if (pakBytes.size() < pak_fmt::kPakHeaderSize) {
        if (outErr) *outErr = "Memory buffer too small for .xtpak header";
        return 0u;
    }
    auto mount = std::make_shared<PakMount>();
    mount->schemePrefix = std::string(schemePrefix);
    mount->sourceLabel = std::string(sourceLabel);
    mount->priority = priority;
    mount->inMemory = true;
    mount->memoryBytes = std::move(pakBytes);

    const uint64_t totalSize = mount->memoryBytes.size();
    auto readSlice = [&mount](uint64_t off, size_t len, std::vector<uint8_t>& dst) -> bool {
        if (off + len > mount->memoryBytes.size()) return false;
        dst.assign(mount->memoryBytes.begin() + static_cast<ptrdiff_t>(off),
                   mount->memoryBytes.begin() + static_cast<ptrdiff_t>(off + len));
        return true;
    };

    const std::span<const uint8_t> hdrSpan(mount->memoryBytes.data(), pak_fmt::kPakHeaderSize);
    if (!PakMount::ParseToc(hdrSpan, totalSize, readSlice, *mount, outErr)) {
        return 0u;
    }
    return InstallParsedPak(std::move(mount));
}

bool Vfs::UnmountPak(uint32_t mountId) {
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t before = pakMounts_.size();
    pakMounts_.erase(std::remove_if(pakMounts_.begin(), pakMounts_.end(),
                                    [&](const std::shared_ptr<PakMount>& m) {
                                        return m && m->mountId == mountId;
                                    }),
                     pakMounts_.end());
    return pakMounts_.size() != before;
}

void Vfs::UnmountAllPaks(std::string_view schemePrefix) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (schemePrefix.empty()) {
        pakMounts_.clear();
        return;
    }
    pakMounts_.erase(std::remove_if(pakMounts_.begin(), pakMounts_.end(),
                                    [&](const std::shared_ptr<PakMount>& m) {
                                        return m && m->schemePrefix == schemePrefix;
                                    }),
                     pakMounts_.end());
}

std::vector<PakMountInfo> Vfs::GetMountedPaks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<PakMountInfo> out;
    out.reserve(pakMounts_.size());
    for (const auto& m : pakMounts_) {
        if (!m) continue;
        PakMountInfo info{};
        info.mountId = m->mountId;
        info.schemePrefix = m->schemePrefix;
        info.sourceLabel = m->sourceLabel;
        info.priority = m->priority;
        info.entryCount = static_cast<uint32_t>(m->entries.size());
        info.totalRawBytes = m->totalRawBytes;
        info.totalStoredBytes = m->totalStoredBytes;
        info.inMemory = m->inMemory;
        out.push_back(std::move(info));
    }
    return out;
}

std::vector<std::string> Vfs::ListPakFiles(std::string_view schemePrefix) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::unordered_set<std::string> seen;
    std::vector<std::string> out;
    for (const auto& m : pakMounts_) {
        if (!m || (!schemePrefix.empty() && m->schemePrefix != schemePrefix)) continue;
        for (const auto& e : m->entries) {
            if (seen.insert(e.path).second) {
                out.push_back(e.path);
            }
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool Vfs::ExistsInPak(std::string_view virtualPath) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& m : pakMounts_) {
        if (!m) continue;
        const auto& prefix = m->schemePrefix;
        if (virtualPath.size() >= prefix.size() &&
            virtualPath.substr(0, prefix.size()) == prefix) {
            const std::string rel = pak_fmt::NormalizeArchivePath(virtualPath.substr(prefix.size()));
            if (!rel.empty() && m->FindEntry(rel) != nullptr) {
                return true;
            }
        }
    }
    return false;
}

Vfs::PakReadStatus Vfs::TryReadPak(std::string_view virtualPath,
                                   std::vector<uint8_t>& outBytes) const {
    std::shared_ptr<PakMount> matchedMount;
    pak_fmt::PakEntryRecord matchedRec{};

    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& m : pakMounts_) {
            if (!m) continue;
            const auto& prefix = m->schemePrefix;
            if (virtualPath.size() >= prefix.size() &&
                virtualPath.substr(0, prefix.size()) == prefix) {
                const std::string rel =
                    pak_fmt::NormalizeArchivePath(virtualPath.substr(prefix.size()));
                if (!rel.empty()) {
                    if (const auto* entry = m->FindEntry(rel)) {
                        matchedMount = m;
                        matchedRec = entry->rec;
                        break;
                    }
                }
            }
        }
    }

    if (!matchedMount) return PakReadStatus::NotFound;
    if (PakMount::DecodeEntryPayload(*matchedMount, matchedRec, outBytes)) {
        return PakReadStatus::Ok;
    }
    return PakReadStatus::CorruptOrError;
}

bool Vfs::TryReadExternal(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const {
    std::vector<std::pair<std::string, ExternalAssetReader>> snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot.reserve(externalReaders_.size());
        for (const auto& kv : externalReaders_) {
            snapshot.push_back(kv);
        }
    }
    for (const auto& [prefix, reader] : snapshot) {
        if (reader && virtualPath.size() >= prefix.size() &&
            virtualPath.substr(0, prefix.size()) == prefix) {
            std::string_view rel = virtualPath.substr(prefix.size());
            while (!rel.empty() && (rel.front() == '/' || rel.front() == '\\')) {
                rel.remove_prefix(1);
            }
            if (reader(rel, outBytes)) return true;
        }
    }
    return false;
}

std::string Vfs::ResolvePath(std::string_view virtualPath) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [prefix, root] : mounts_) {
        if (virtualPath.size() >= prefix.size() &&
            virtualPath.substr(0, prefix.size()) == prefix) {
            std::string_view rel = virtualPath.substr(prefix.size());
            while (!rel.empty() && (rel.front() == '/' || rel.front() == '\\')) {
                rel.remove_prefix(1);
            }
            if (root.empty()) return std::string(rel);
            if (rel.empty()) return root;
            return root + "/" + std::string(rel);
        }
    }
    return std::string(virtualPath);
}

bool Vfs::Exists(std::string_view virtualPath) const {
    if (ExistsInPak(virtualPath)) return true;
    const std::string p = ResolvePath(virtualPath);
    if (!p.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) return true;
    }
    std::vector<uint8_t> probe;
    return TryReadExternal(virtualPath, probe);
}

bool Vfs::ReadText(std::string_view virtualPath, std::string& outText) const {
    std::vector<uint8_t> pakRaw;
    const PakReadStatus pakSt = TryReadPak(virtualPath, pakRaw);
    if (pakSt == PakReadStatus::Ok) {
        outText.assign(reinterpret_cast<const char*>(pakRaw.data()), pakRaw.size());
        return true;
    }
    if (pakSt == PakReadStatus::CorruptOrError) {
        outText.clear();
        return false;
    }

    const std::string p = ResolvePath(virtualPath);
    std::ifstream ifs(p, std::ios::in | std::ios::binary);
    if (ifs.is_open()) {
        outText.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        return ifs.good() || ifs.eof();
    }
    std::vector<uint8_t> raw;
    if (TryReadExternal(virtualPath, raw)) {
        outText.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
        return true;
    }
    return false;
}

bool Vfs::WriteText(std::string_view virtualPath, std::string_view content) const {
    const std::string p = ResolvePath(virtualPath);
    if (p.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(p).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream ofs(p, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) return false;
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    return ofs.good();
}

bool Vfs::ReadBinary(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const {
    const PakReadStatus pakSt = TryReadPak(virtualPath, outBytes);
    if (pakSt == PakReadStatus::Ok) return true;
    if (pakSt == PakReadStatus::CorruptOrError) {
        outBytes.clear();
        return false;
    }

    const std::string p = ResolvePath(virtualPath);
    std::ifstream ifs(p, std::ios::in | std::ios::binary | std::ios::ate);
    if (ifs.is_open()) {
        const auto sz = ifs.tellg();
        if (sz < 0) return false;
        outBytes.resize(static_cast<size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        if (sz > 0) {
            ifs.read(reinterpret_cast<char*>(outBytes.data()), sz);
        }
        return ifs.good() || ifs.eof();
    }
    return TryReadExternal(virtualPath, outBytes);
}

bool Vfs::WriteBinary(std::string_view virtualPath, std::span<const uint8_t> bytes) const {
    const std::string p = ResolvePath(virtualPath);
    if (p.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(p).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream ofs(p, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) return false;
    if (!bytes.empty()) {
        ofs.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    return ofs.good();
}

bool Vfs::WriteBinaryAtomic(std::string_view virtualPath, std::span<const uint8_t> bytes,
                            std::string* outErr) const {
    const std::string finalPathStr = ResolvePath(virtualPath);
    if (finalPathStr.empty()) {
        if (outErr) *outErr = "Empty target path for atomic write";
        return false;
    }

    const std::filesystem::path finalPath(finalPathStr);
    std::error_code ec;
    const auto parent = finalPath.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            if (outErr) *outErr = "Failed to create directory: " + ec.message();
            return false;
        }
    }

    const std::filesystem::path tmpPath(finalPathStr + ".tmp");
    {
        std::ofstream ofs(tmpPath, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!ofs.is_open()) {
            if (outErr) *outErr = "Failed to open temporary file: " + tmpPath.string();
            return false;
        }
        if (!bytes.empty()) {
            ofs.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmpPath, ec);
            if (outErr) *outErr = "Failed writing temporary file: " + tmpPath.string();
            return false;
        }
    }

    const auto writtenSz = std::filesystem::file_size(tmpPath, ec);
    if (ec || writtenSz != bytes.size()) {
        std::filesystem::remove(tmpPath, ec);
        if (outErr) *outErr = "Temporary file size verification mismatch";
        return false;
    }

    std::filesystem::rename(tmpPath, finalPath, ec);
    if (ec) {
        std::filesystem::remove(tmpPath, ec);
        if (outErr) *outErr = "Atomic rename failed: " + ec.message();
        return false;
    }
    return true;
}

bool Vfs::WriteTextAtomic(std::string_view virtualPath, std::string_view content,
                          std::string* outErr) const {
    return WriteBinaryAtomic(
        virtualPath,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(content.data()), content.size()),
        outErr);
}

}  // namespace engine
