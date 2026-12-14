#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace engine::pak_fmt {

// E15: Zero-dependency .xtpak binary archive wire format, IEEE CRC32, FNV-1a 64-bit path hash,
// and compact lossless FastLz (LZ77 sliding-window) codec. Strictly C++20 stdlib only (ENG-C-01).

inline constexpr char kPakMagic[8] = {'X', 'T', 'P', 'A', 'K', '0', '0', '1'};
inline constexpr uint32_t kPakVersion = 1u;
inline constexpr size_t kPakHeaderSize = 32u;
inline constexpr size_t kPakEntrySize = 48u;

enum class CompressionMethod : uint32_t {
    None = 0u,
    FastLz = 1u,
};

struct PakHeader {
    uint32_t version = kPakVersion;
    uint32_t flags = 0u;
    uint32_t entryCount = 0u;
    uint32_t tocCrc32 = 0u;
    uint64_t tocOffset = 0u;
};

struct PakEntryRecord {
    uint64_t pathHash = 0u;
    uint64_t dataOffset = 0u;
    uint64_t rawSize = 0u;
    uint64_t storedSize = 0u;
    uint32_t rawCrc32 = 0u;
    uint32_t compression = 0u;
    uint32_t pathOffset = 0u;
    uint32_t pathLength = 0u;
};

// Little-endian serialization helpers
inline void WriteU32LE(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

inline void WriteU64LE(uint8_t* dst, uint64_t v) noexcept {
    for (uint32_t i = 0u; i < 8u; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xFFull);
    }
}

inline uint32_t ReadU32LE(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) | (static_cast<uint32_t>(src[3]) << 24u);
}

inline uint64_t ReadU64LE(const uint8_t* src) noexcept {
    uint64_t v = 0ull;
    for (uint32_t i = 0u; i < 8u; ++i) {
        v |= (static_cast<uint64_t>(src[i]) << (i * 8u));
    }
    return v;
}

inline void EncodeHeader(const PakHeader& hdr, uint8_t out[kPakHeaderSize]) noexcept {
    std::memcpy(out, kPakMagic, 8u);
    WriteU32LE(out + 8u, hdr.version);
    WriteU32LE(out + 12u, hdr.flags);
    WriteU32LE(out + 16u, hdr.entryCount);
    WriteU32LE(out + 20u, hdr.tocCrc32);
    WriteU64LE(out + 24u, hdr.tocOffset);
}

inline bool DecodeHeader(std::span<const uint8_t> bytes, PakHeader& outHdr) noexcept {
    if (bytes.size() < kPakHeaderSize) return false;
    if (std::memcmp(bytes.data(), kPakMagic, 8u) != 0) return false;
    outHdr.version = ReadU32LE(bytes.data() + 8u);
    outHdr.flags = ReadU32LE(bytes.data() + 12u);
    outHdr.entryCount = ReadU32LE(bytes.data() + 16u);
    outHdr.tocCrc32 = ReadU32LE(bytes.data() + 20u);
    outHdr.tocOffset = ReadU64LE(bytes.data() + 24u);
    return outHdr.version == kPakVersion;
}

inline void EncodeEntry(const PakEntryRecord& rec, uint8_t out[kPakEntrySize]) noexcept {
    WriteU64LE(out + 0u, rec.pathHash);
    WriteU64LE(out + 8u, rec.dataOffset);
    WriteU64LE(out + 16u, rec.rawSize);
    WriteU64LE(out + 24u, rec.storedSize);
    WriteU32LE(out + 32u, rec.rawCrc32);
    WriteU32LE(out + 36u, rec.compression);
    WriteU32LE(out + 40u, rec.pathOffset);
    WriteU32LE(out + 44u, rec.pathLength);
}

inline void DecodeEntry(const uint8_t* src, PakEntryRecord& outRec) noexcept {
    outRec.pathHash = ReadU64LE(src + 0u);
    outRec.dataOffset = ReadU64LE(src + 8u);
    outRec.rawSize = ReadU64LE(src + 16u);
    outRec.storedSize = ReadU64LE(src + 24u);
    outRec.rawCrc32 = ReadU32LE(src + 32u);
    outRec.compression = ReadU32LE(src + 36u);
    outRec.pathOffset = ReadU32LE(src + 40u);
    outRec.pathLength = ReadU32LE(src + 44u);
}

// IEEE 802.3 CRC32 (polynomial 0xEDB88320)
inline const std::array<uint32_t, 256>& GetCrc32Table() noexcept {
    static const std::array<uint32_t, 256> kTable = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0u; i < 256u; ++i) {
            uint32_t c = i;
            for (uint32_t b = 0u; b < 8u; ++b) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
            }
            t[i] = c;
        }
        return t;
    }();
    return kTable;
}

inline uint32_t UpdateCrc32(uint32_t crc, std::span<const uint8_t> data) noexcept {
    const auto& table = GetCrc32Table();
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (const uint8_t b : data) {
        c = table[(c ^ b) & 0xFFu] ^ (c >> 8u);
    }
    return c ^ 0xFFFFFFFFu;
}

inline uint32_t ComputeCrc32(std::span<const uint8_t> data) noexcept {
    return UpdateCrc32(0u, data);
}

// Normalize relative archive paths: forward slashes, collapse duplicate slashes, strip leading "./" or "/"
inline std::string NormalizeArchivePath(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prevSlash = true;  // strips leading slashes automatically
    for (char c : raw) {
        if (c == '\\') c = '/';
        if (c == '/') {
            if (!prevSlash) {
                out.push_back('/');
                prevSlash = true;
            }
        } else {
            out.push_back(c);
            prevSlash = false;
        }
    }
    while (out.size() >= 2u && out[0] == '.' && out[1] == '/') {
        out.erase(0, 2u);
    }
    while (!out.empty() && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

// 64-bit FNV-1a hash
inline uint64_t HashPath64(std::string_view normalizedPath) noexcept {
    uint64_t h = 14695981039346656037ull;
    for (const char c : normalizedPath) {
        h ^= static_cast<uint8_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

// Compact lossless LZ77 byte-stream encoder (32KB window, 3..130 byte matches, O(N) 3-byte hash).
// Token layout:
//   tag < 128 : literal run of (tag + 1) raw bytes follow
//   tag >= 128: back-reference match of length ((tag & 0x7F) + 3), followed by 2-byte LE distance (1..32768)
inline bool CompressFastLz(std::span<const uint8_t> src, std::vector<uint8_t>& outCompressed) {
    outCompressed.clear();
    if (src.empty()) return true;

    constexpr size_t kWindowMax = 32768u;
    constexpr size_t kMinMatch = 3u;
    constexpr size_t kMaxMatch = 130u;
    constexpr size_t kHashSize = 4096u;

    std::vector<int32_t> head(kHashSize, -1);
    auto hash3 = [](const uint8_t* p) noexcept -> uint32_t {
        const uint32_t v = (static_cast<uint32_t>(p[0]) << 16u) |
                           (static_cast<uint32_t>(p[1]) << 8u) | static_cast<uint32_t>(p[2]);
        return ((v * 2654435761u) >> 20u) & static_cast<uint32_t>(kHashSize - 1u);
    };

    outCompressed.reserve(src.size());
    std::vector<uint8_t> pendingLit;
    pendingLit.reserve(128u);

    auto flushLiterals = [&]() {
        size_t off = 0u;
        while (off < pendingLit.size()) {
            const size_t chunk = std::min<size_t>(128u, pendingLit.size() - off);
            outCompressed.push_back(static_cast<uint8_t>(chunk - 1u));
            outCompressed.insert(outCompressed.end(), pendingLit.begin() + static_cast<ptrdiff_t>(off),
                                 pendingLit.begin() + static_cast<ptrdiff_t>(off + chunk));
            off += chunk;
        }
        pendingLit.clear();
    };

    const size_t n = src.size();
    size_t i = 0u;
    while (i < n) {
        size_t bestLen = 0u;
        size_t bestDist = 0u;

        if (i + kMinMatch <= n) {
            const uint32_t h = hash3(src.data() + i);
            const int32_t candidate = head[h];
            head[h] = static_cast<int32_t>(i);

            if (candidate >= 0) {
                const size_t dist = i - static_cast<size_t>(candidate);
                if (dist >= 1u && dist <= kWindowMax) {
                    const size_t maxL = std::min(kMaxMatch, n - i);
                    size_t l = 0u;
                    while (l < maxL && src[static_cast<size_t>(candidate) + l] == src[i + l]) {
                        ++l;
                    }
                    if (l >= kMinMatch) {
                        bestLen = l;
                        bestDist = dist;
                    }
                }
            }
        }

        if (bestLen >= kMinMatch) {
            flushLiterals();
            outCompressed.push_back(static_cast<uint8_t>(0x80u | ((bestLen - kMinMatch) & 0x7Fu)));
            const uint16_t dist16 = static_cast<uint16_t>(bestDist - 1u);
            outCompressed.push_back(static_cast<uint8_t>(dist16 & 0xFFu));
            outCompressed.push_back(static_cast<uint8_t>((dist16 >> 8u) & 0xFFu));
            // Populate hash for skipped positions so nearby future matches stay strong
            const size_t endSkip = std::min(i + bestLen, n >= kMinMatch ? n - kMinMatch + 1u : 0u);
            for (size_t k = i + 1u; k < endSkip; ++k) {
                head[hash3(src.data() + k)] = static_cast<int32_t>(k);
            }
            i += bestLen;
        } else {
            pendingLit.push_back(src[i]);
            if (pendingLit.size() == 128u) {
                flushLiterals();
            }
            ++i;
        }
    }
    flushLiterals();
    return true;
}

inline bool DecompressFastLz(std::span<const uint8_t> compressed, size_t expectedRawSize,
                             std::vector<uint8_t>& outRaw) {
    outRaw.clear();
    if (expectedRawSize == 0u) {
        return compressed.empty();
    }
    outRaw.reserve(expectedRawSize);
    size_t inPos = 0u;
    const size_t inSize = compressed.size();

    while (inPos < inSize) {
        const uint8_t tag = compressed[inPos++];
        if ((tag & 0x80u) == 0u) {
            const size_t litLen = static_cast<size_t>(tag) + 1u;
            if (inPos + litLen > inSize) return false;
            if (outRaw.size() + litLen > expectedRawSize) return false;
            outRaw.insert(outRaw.end(), compressed.data() + inPos,
                          compressed.data() + inPos + litLen);
            inPos += litLen;
        } else {
            if (inPos + 2u > inSize) return false;
            const size_t matchLen = static_cast<size_t>(tag & 0x7Fu) + 3u;
            const size_t dist = static_cast<size_t>(compressed[inPos]) |
                                (static_cast<size_t>(compressed[inPos + 1u]) << 8u);
            inPos += 2u;
            const size_t offset = dist + 1u;
            if (offset > outRaw.size()) return false;
            if (outRaw.size() + matchLen > expectedRawSize) return false;
            // Byte-by-byte copy handles overlapping RLE-style matches cleanly
            for (size_t k = 0u; k < matchLen; ++k) {
                const uint8_t b = outRaw[outRaw.size() - offset];
                outRaw.push_back(b);
            }
        }
    }
    return outRaw.size() == expectedRawSize;
}

}  // namespace engine::pak_fmt
