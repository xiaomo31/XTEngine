#include "ui/ttf_sdf_font.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace engine::ui {
namespace {

constexpr uint32_t MakeTag(char a, char b, char c, char d) noexcept {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint32_t>(static_cast<uint8_t>(d));
}

bool ReadU8(std::span<const uint8_t> d, size_t off, uint8_t& out) noexcept {
    if (off >= d.size()) return false;
    out = d[off];
    return true;
}

bool ReadU16BE(std::span<const uint8_t> d, size_t off, uint16_t& out) noexcept {
    if (off + 2 > d.size()) return false;
    out = static_cast<uint16_t>((static_cast<uint16_t>(d[off]) << 8) |
                                static_cast<uint16_t>(d[off + 1]));
    return true;
}

bool ReadI16BE(std::span<const uint8_t> d, size_t off, int16_t& out) noexcept {
    uint16_t u = 0;
    if (!ReadU16BE(d, off, u)) return false;
    out = static_cast<int16_t>(u);
    return true;
}

bool ReadU32BE(std::span<const uint8_t> d, size_t off, uint32_t& out) noexcept {
    if (off + 4 > d.size()) return false;
    out = (static_cast<uint32_t>(d[off]) << 24) |
          (static_cast<uint32_t>(d[off + 1]) << 16) |
          (static_cast<uint32_t>(d[off + 2]) << 8) |
          static_cast<uint32_t>(d[off + 3]);
    return true;
}

// 内置 5x7 矢量回退位图（无系统字体或缺失码点时的零依赖高清 SDF 回退）
constexpr uint8_t kFallbackAscii5x7[95][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, {0x04,0x04,0x04,0x04,0x04,0x00,0x04},
    {0x0A,0x0A,0x0A,0x00,0x00,0x00,0x00}, {0x0A,0x1F,0x0A,0x0A,0x1F,0x0A,0x00},
    {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, {0x18,0x19,0x02,0x04,0x08,0x13,0x03},
    {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D}, {0x04,0x04,0x08,0x00,0x00,0x00,0x00},
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, {0x08,0x04,0x02,0x02,0x02,0x04,0x08},
    {0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, {0x00,0x04,0x04,0x1F,0x04,0x04,0x00},
    {0x00,0x00,0x00,0x00,0x04,0x04,0x08}, {0x00,0x00,0x00,0x1F,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, {0x01,0x02,0x02,0x04,0x08,0x08,0x10},
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
    {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E},
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
    {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}, {0x00,0x0C,0x0C,0x00,0x0C,0x04,0x08},
    {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00},
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, {0x0E,0x11,0x01,0x02,0x04,0x00,0x04},
    {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},
    {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, {0x11,0x12,0x14,0x18,0x14,0x12,0x11},
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, {0x11,0x1B,0x15,0x15,0x11,0x11,0x11},
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D},
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, {0x11,0x11,0x11,0x11,0x11,0x11,0x0E},
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, {0x11,0x11,0x11,0x15,0x15,0x15,0x0A},
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, {0x11,0x11,0x0A,0x04,0x04,0x04,0x04},
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E},
    {0x10,0x08,0x08,0x04,0x02,0x02,0x01}, {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E},
    {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, {0x00,0x00,0x00,0x00,0x00,0x00,0x1F},
    {0x08,0x04,0x02,0x00,0x00,0x00,0x00}, {0x00,0x00,0x0E,0x01,0x0F,0x11,0x0F},
    {0x10,0x10,0x16,0x19,0x11,0x11,0x1E}, {0x00,0x00,0x0E,0x10,0x10,0x11,0x0E},
    {0x01,0x01,0x0D,0x13,0x11,0x11,0x0F}, {0x00,0x00,0x0E,0x11,0x1F,0x10,0x0E},
    {0x06,0x09,0x08,0x1C,0x08,0x08,0x08}, {0x00,0x0F,0x11,0x11,0x0F,0x01,0x0E},
    {0x10,0x10,0x16,0x19,0x11,0x11,0x11}, {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E},
    {0x02,0x00,0x06,0x02,0x02,0x12,0x0C}, {0x10,0x10,0x12,0x14,0x18,0x14,0x12},
    {0x0C,0x04,0x04,0x04,0x04,0x04,0x0E}, {0x00,0x00,0x1A,0x15,0x15,0x11,0x11},
    {0x00,0x00,0x16,0x19,0x11,0x11,0x11}, {0x00,0x00,0x0E,0x11,0x11,0x11,0x0E},
    {0x00,0x00,0x1E,0x11,0x1E,0x10,0x10}, {0x00,0x00,0x0D,0x13,0x0F,0x01,0x01},
    {0x00,0x00,0x16,0x19,0x10,0x10,0x10}, {0x00,0x00,0x0E,0x10,0x0E,0x01,0x1E},
    {0x08,0x08,0x1C,0x08,0x08,0x09,0x06}, {0x00,0x00,0x11,0x11,0x11,0x13,0x0D},
    {0x00,0x00,0x11,0x11,0x11,0x0A,0x04}, {0x00,0x00,0x11,0x11,0x15,0x15,0x0A},
    {0x00,0x00,0x11,0x0A,0x04,0x0A,0x11}, {0x00,0x00,0x11,0x11,0x0F,0x01,0x0E},
    {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F}, {0x02,0x04,0x04,0x08,0x04,0x04,0x02},
    {0x04,0x04,0x04,0x04,0x04,0x04,0x04}, {0x08,0x04,0x04,0x02,0x04,0x04,0x08},
    {0x00,0x08,0x15,0x02,0x00,0x00,0x00},
};

float DistToBox(float px, float py, float x0, float y0, float x1, float y1) noexcept {
    const float cx = 0.5f * (x0 + x1);
    const float cy = 0.5f * (y0 + y1);
    const float hx = 0.5f * (x1 - x0);
    const float hy = 0.5f * (y1 - y0);
    const float dx = std::fabs(px - cx) - hx;
    const float dy = std::fabs(py - cy) - hy;
    const float ox = std::max(dx, 0.0f);
    const float oy = std::max(dy, 0.0f);
    const float outDist = std::sqrt(ox * ox + oy * oy);
    const float inDist = std::min(std::max(dx, dy), 0.0f);
    return outDist + inDist;  // 负值在盒内，正值在盒外
}

float DistToSegment(float px, float py, float ax, float ay, float bx, float by) noexcept {
    const float dx = bx - ax;
    const float dy = by - ay;
    const float lenSq = dx * dx + dy * dy;
    float t = 0.0f;
    if (lenSq > 1e-8f) {
        t = std::clamp(((px - ax) * dx + (py - ay) * dy) / lenSq, 0.0f, 1.0f);
    }
    const float cx = ax + dx * t - px;
    const float cy = ay + dy * t - py;
    return std::sqrt(cx * cx + cy * cy);
}

bool IsWideCjkCodepoint(uint32_t cp) noexcept {
    return (cp >= 0x2E80u && cp <= 0x9FFFu) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE30u && cp <= 0xFE6Fu) ||
           (cp >= 0xFF00u && cp <= 0xFF60u) ||
           (cp >= 0x20000u && cp <= 0x2FA1Fu);
}

uint8_t EncodeSdfByte(float signedDistPx, float spreadPx) noexcept {
    const float denom = std::max(0.5f, 2.0f * spreadPx);
    const float norm = std::clamp(0.5f + signedDistPx / denom, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(norm * 255.0f));
}

}  // namespace

uint32_t DecodeUtf8Next(std::string_view utf8, size_t& cursor) noexcept {
    if (cursor >= utf8.size()) return 0u;
    const uint8_t b0 = static_cast<uint8_t>(utf8[cursor]);
    if (b0 < 0x80u) {
        ++cursor;
        return static_cast<uint32_t>(b0);
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (cursor + 1 >= utf8.size()) {
            ++cursor;
            return 0xFFFDu;
        }
        const uint8_t b1 = static_cast<uint8_t>(utf8[cursor + 1]);
        if ((b1 & 0xC0u) != 0x80u) {
            ++cursor;
            return 0xFFFDu;
        }
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x1Fu) << 6) |
                            static_cast<uint32_t>(b1 & 0x3Fu);
        if (cp < 0x80u) {
            ++cursor;
            return 0xFFFDu;
        }
        cursor += 2;
        return cp;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (cursor + 2 >= utf8.size()) {
            ++cursor;
            return 0xFFFDu;
        }
        const uint8_t b1 = static_cast<uint8_t>(utf8[cursor + 1]);
        const uint8_t b2 = static_cast<uint8_t>(utf8[cursor + 2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
            ++cursor;
            return 0xFFFDu;
        }
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
                            (static_cast<uint32_t>(b1 & 0x3Fu) << 6) |
                            static_cast<uint32_t>(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            ++cursor;
            return 0xFFFDu;
        }
        cursor += 3;
        return cp;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (cursor + 3 >= utf8.size()) {
            ++cursor;
            return 0xFFFDu;
        }
        const uint8_t b1 = static_cast<uint8_t>(utf8[cursor + 1]);
        const uint8_t b2 = static_cast<uint8_t>(utf8[cursor + 2]);
        const uint8_t b3 = static_cast<uint8_t>(utf8[cursor + 3]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
            ++cursor;
            return 0xFFFDu;
        }
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07u) << 18) |
                            (static_cast<uint32_t>(b1 & 0x3Fu) << 12) |
                            (static_cast<uint32_t>(b2 & 0x3Fu) << 6) |
                            static_cast<uint32_t>(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            ++cursor;
            return 0xFFFDu;
        }
        cursor += 4;
        return cp;
    }
    ++cursor;
    return 0xFFFDu;
}

std::vector<uint32_t> DecodeUtf8All(std::string_view utf8) {
    std::vector<uint32_t> cps;
    cps.reserve(utf8.size());
    size_t pos = 0;
    while (pos < utf8.size()) {
        cps.push_back(DecodeUtf8Next(utf8, pos));
    }
    return cps;
}

// ==================== TrueTypeFont ====================

bool TrueTypeFont::LoadFromFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const std::streamoff sz = ifs.tellg();
    if (sz <= 12 || sz > 96 * 1024 * 1024) return false;
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) return false;
    return LoadFromMemory(std::move(buf), path);
}

bool TrueTypeFont::LoadFromMemory(std::vector<uint8_t> data, std::string debugName) {
    loaded_ = false;
    data_ = std::move(data);
    name_ = std::move(debugName);
    if (data_.size() < 12) return false;

    uint32_t tag = 0;
    if (!ReadU32BE(data_, 0, tag)) return false;

    if (tag == MakeTag('t', 't', 'c', 'f')) {
        // TrueType Collection：扫描其中第一个具备 glyf + loca + cmap 的 TrueType 子字体
        uint32_t numFonts = 0;
        if (!ReadU32BE(data_, 8, numFonts)) return false;
        numFonts = std::min<uint32_t>(numFonts, 64u);
        for (uint32_t i = 0; i < numFonts; ++i) {
            uint32_t subOff = 0;
            if (!ReadU32BE(data_, 12u + i * 4u, subOff)) break;
            if (ParseFontAtOffset(subOff)) {
                loaded_ = true;
                return true;
            }
        }
        data_.clear();
        return false;
    }

    if (ParseFontAtOffset(0u)) {
        loaded_ = true;
        return true;
    }
    data_.clear();
    return false;
}

bool TrueTypeFont::FindTable(uint32_t sfntOffset, uint32_t tag, uint32_t& outOffset,
                             uint32_t& outLength) const noexcept {
    uint16_t numTables = 0;
    if (!ReadU16BE(data_, static_cast<size_t>(sfntOffset) + 4u, numTables)) return false;
    const size_t dirBase = static_cast<size_t>(sfntOffset) + 12u;
    if (dirBase + static_cast<size_t>(numTables) * 16u > data_.size()) return false;

    for (uint16_t i = 0; i < numTables; ++i) {
        const size_t rec = dirBase + static_cast<size_t>(i) * 16u;
        uint32_t t = 0, off = 0, len = 0;
        if (!ReadU32BE(data_, rec, t) || !ReadU32BE(data_, rec + 8u, off) ||
            !ReadU32BE(data_, rec + 12u, len)) {
            return false;
        }
        if (t == tag) {
            if (static_cast<size_t>(off) + static_cast<size_t>(len) > data_.size()) return false;
            outOffset = off;
            outLength = len;
            return true;
        }
    }
    return false;
}

bool TrueTypeFont::ParseFontAtOffset(uint32_t sfntOffset) {
    uint32_t sfntTag = 0;
    if (!ReadU32BE(data_, sfntOffset, sfntTag)) return false;
    // 仅接受 TrueType 轮廓格式（0x00010000 或 'true'），跳过 'OTTO' CFF
    if (sfntTag != 0x00010000u && sfntTag != MakeTag('t', 'r', 'u', 'e')) {
        return false;
    }

    if (!FindTable(sfntOffset, MakeTag('h', 'e', 'a', 'd'), headOff_, headLen_) || headLen_ < 54u)
        return false;
    if (!FindTable(sfntOffset, MakeTag('m', 'a', 'x', 'p'), maxpOff_, maxpLen_) || maxpLen_ < 6u)
        return false;
    if (!FindTable(sfntOffset, MakeTag('h', 'h', 'e', 'a'), hheaOff_, hheaLen_) || hheaLen_ < 36u)
        return false;
    if (!FindTable(sfntOffset, MakeTag('h', 'm', 't', 'x'), hmtxOff_, hmtxLen_) || hmtxLen_ < 4u)
        return false;
    if (!FindTable(sfntOffset, MakeTag('c', 'm', 'a', 'p'), cmapOff_, cmapLen_) || cmapLen_ < 4u)
        return false;
    if (!FindTable(sfntOffset, MakeTag('l', 'o', 'c', 'a'), locaOff_, locaLen_)) return false;
    if (!FindTable(sfntOffset, MakeTag('g', 'l', 'y', 'f'), glyfOff_, glyfLen_)) return false;

    if (!ReadU16BE(data_, headOff_ + 18u, unitsPerEm_) || unitsPerEm_ == 0u) return false;
    if (!ReadI16BE(data_, headOff_ + 50u, indexToLocFormat_)) return false;
    if (indexToLocFormat_ != 0 && indexToLocFormat_ != 1) return false;

    if (!ReadU16BE(data_, maxpOff_ + 4u, numGlyphs_) || numGlyphs_ == 0u) return false;
    if (!ReadI16BE(data_, hheaOff_ + 4u, ascent_)) return false;
    if (!ReadI16BE(data_, hheaOff_ + 6u, descent_)) return false;
    if (!ReadI16BE(data_, hheaOff_ + 8u, lineGap_)) return false;
    if (!ReadU16BE(data_, hheaOff_ + 34u, numberOfHMetrics_) || numberOfHMetrics_ == 0u)
        return false;

    // 扫描 cmap 子表：优先记录 Format 12（完整 Unicode）与 Format 4（BMP）
    cmapFormat12Off_ = 0;
    cmapFormat4Off_ = 0;
    uint16_t numSubtables = 0;
    if (!ReadU16BE(data_, cmapOff_ + 2u, numSubtables)) return false;
    for (uint16_t i = 0; i < numSubtables; ++i) {
        const size_t rec = static_cast<size_t>(cmapOff_) + 4u + static_cast<size_t>(i) * 8u;
        uint16_t platformId = 0, encodingId = 0;
        uint32_t subRel = 0;
        if (!ReadU16BE(data_, rec, platformId) || !ReadU16BE(data_, rec + 2u, encodingId) ||
            !ReadU32BE(data_, rec + 4u, subRel)) {
            break;
        }
        const bool isUnicodePlatform =
            (platformId == 3u && (encodingId == 1u || encodingId == 10u)) || (platformId == 0u);
        if (!isUnicodePlatform) continue;
        const size_t subAbs = static_cast<size_t>(cmapOff_) + static_cast<size_t>(subRel);
        uint16_t fmt = 0;
        if (!ReadU16BE(data_, subAbs, fmt)) continue;
        if (fmt == 12u && cmapFormat12Off_ == 0u) {
            cmapFormat12Off_ = static_cast<uint32_t>(subAbs);
        } else if (fmt == 4u && cmapFormat4Off_ == 0u) {
            cmapFormat4Off_ = static_cast<uint32_t>(subAbs);
        }
    }
    return (cmapFormat12Off_ != 0u || cmapFormat4Off_ != 0u);
}

uint32_t TrueTypeFont::FindGlyphIndex(uint32_t codepoint) const noexcept {
    if (!loaded_) return 0u;

    // 1. Format 12: 32-bit segmented coverage (O(log N))
    if (cmapFormat12Off_ != 0u) {
        uint32_t numGroups = 0;
        if (ReadU32BE(data_, static_cast<size_t>(cmapFormat12Off_) + 12u, numGroups)) {
            const size_t groupsBase = static_cast<size_t>(cmapFormat12Off_) + 16u;
            if (groupsBase + static_cast<size_t>(numGroups) * 12u <= data_.size()) {
                uint32_t lo = 0, hi = numGroups;
                while (lo < hi) {
                    const uint32_t mid = lo + (hi - lo) / 2u;
                    const size_t gOff = groupsBase + static_cast<size_t>(mid) * 12u;
                    uint32_t startCp = 0, endCp = 0, startGid = 0;
                    if (!ReadU32BE(data_, gOff, startCp) ||
                        !ReadU32BE(data_, gOff + 4u, endCp) ||
                        !ReadU32BE(data_, gOff + 8u, startGid)) {
                        break;
                    }
                    if (codepoint < startCp) {
                        hi = mid;
                    } else if (codepoint > endCp) {
                        lo = mid + 1u;
                    } else {
                        const uint32_t gid = startGid + (codepoint - startCp);
                        return (gid < numGlyphs_) ? gid : 0u;
                    }
                }
            }
        }
    }

    // 2. Format 4: 16-bit BMP segmented delta/range mapping (O(log N))
    if (cmapFormat4Off_ != 0u && codepoint <= 0xFFFFu) {
        const size_t base = static_cast<size_t>(cmapFormat4Off_);
        uint16_t segCountX2 = 0;
        if (!ReadU16BE(data_, base + 6u, segCountX2) || segCountX2 < 2u || (segCountX2 & 1u) != 0u) {
            return 0u;
        }
        const uint16_t segCount = segCountX2 / 2u;
        const size_t endCodeOff = base + 14u;
        const size_t startCodeOff = endCodeOff + segCountX2 + 2u;
        const size_t idDeltaOff = startCodeOff + segCountX2;
        const size_t idRangeOff = idDeltaOff + segCountX2;
        if (idRangeOff + segCountX2 > data_.size()) return 0u;

        uint16_t lo = 0, hi = segCount;
        while (lo < hi) {
            const uint16_t mid = static_cast<uint16_t>(lo + (hi - lo) / 2u);
            uint16_t endC = 0;
            if (!ReadU16BE(data_, endCodeOff + static_cast<size_t>(mid) * 2u, endC)) return 0u;
            if (codepoint <= endC) {
                hi = mid;
            } else {
                lo = static_cast<uint16_t>(mid + 1u);
            }
        }
        if (lo < segCount) {
            const size_t idxBytes = static_cast<size_t>(lo) * 2u;
            uint16_t startC = 0, endC = 0, rangeOff = 0;
            int16_t idDelta = 0;
            if (!ReadU16BE(data_, startCodeOff + idxBytes, startC) ||
                !ReadU16BE(data_, endCodeOff + idxBytes, endC) ||
                !ReadI16BE(data_, idDeltaOff + idxBytes, idDelta) ||
                !ReadU16BE(data_, idRangeOff + idxBytes, rangeOff)) {
                return 0u;
            }
            if (codepoint >= startC && codepoint <= endC) {
                uint32_t gid = 0u;
                if (rangeOff == 0u) {
                    gid = (codepoint + static_cast<uint32_t>(static_cast<uint16_t>(idDelta))) & 0xFFFFu;
                } else {
                    const size_t glyphIdAddr =
                        idRangeOff + idxBytes + rangeOff + static_cast<size_t>(codepoint - startC) * 2u;
                    uint16_t rawGid = 0;
                    if (!ReadU16BE(data_, glyphIdAddr, rawGid)) return 0u;
                    if (rawGid != 0u) {
                        gid = (static_cast<uint32_t>(rawGid) +
                               static_cast<uint32_t>(static_cast<uint16_t>(idDelta))) &
                              0xFFFFu;
                    }
                }
                return (gid < numGlyphs_) ? gid : 0u;
            }
        }
    }
    return 0u;
}

void TrueTypeFont::GetHorizontalMetrics(uint32_t glyphIndex, int32_t& outAdvanceWidth,
                                        int32_t& outLeftSideBearing) const noexcept {
    outAdvanceWidth = static_cast<int32_t>(unitsPerEm_) / 2;
    outLeftSideBearing = 0;
    if (!loaded_ || numberOfHMetrics_ == 0u) return;

    if (glyphIndex < numberOfHMetrics_) {
        uint16_t adv = 0;
        int16_t lsb = 0;
        const size_t off = static_cast<size_t>(hmtxOff_) + static_cast<size_t>(glyphIndex) * 4u;
        if (ReadU16BE(data_, off, adv) && ReadI16BE(data_, off + 2u, lsb)) {
            outAdvanceWidth = static_cast<int32_t>(adv);
            outLeftSideBearing = static_cast<int32_t>(lsb);
        }
    } else {
        uint16_t adv = 0;
        const size_t lastOff =
            static_cast<size_t>(hmtxOff_) + static_cast<size_t>(numberOfHMetrics_ - 1u) * 4u;
        if (ReadU16BE(data_, lastOff, adv)) {
            outAdvanceWidth = static_cast<int32_t>(adv);
        }
        int16_t lsb = 0;
        const size_t lsbOff = static_cast<size_t>(hmtxOff_) +
                              static_cast<size_t>(numberOfHMetrics_) * 4u +
                              static_cast<size_t>(glyphIndex - numberOfHMetrics_) * 2u;
        if (ReadI16BE(data_, lsbOff, lsb)) {
            outLeftSideBearing = static_cast<int32_t>(lsb);
        }
    }
}

bool TrueTypeFont::GetGlyphByteRange(uint32_t glyphIndex, uint32_t& outOffset,
                                     uint32_t& outLength) const noexcept {
    if (glyphIndex >= numGlyphs_) return false;
    uint32_t o0 = 0, o1 = 0;
    if (indexToLocFormat_ == 0) {
        uint16_t a = 0, b = 0;
        const size_t pos = static_cast<size_t>(locaOff_) + static_cast<size_t>(glyphIndex) * 2u;
        if (!ReadU16BE(data_, pos, a) || !ReadU16BE(data_, pos + 2u, b)) return false;
        o0 = static_cast<uint32_t>(a) * 2u;
        o1 = static_cast<uint32_t>(b) * 2u;
    } else {
        const size_t pos = static_cast<size_t>(locaOff_) + static_cast<size_t>(glyphIndex) * 4u;
        if (!ReadU32BE(data_, pos, o0) || !ReadU32BE(data_, pos + 4u, o1)) return false;
    }
    if (o1 < o0 || o1 > glyfLen_) return false;
    outOffset = glyfOff_ + o0;
    outLength = o1 - o0;
    return true;
}

bool TrueTypeFont::ExtractGlyphContours(uint32_t glyphIndex, int depth,
                                        std::vector<std::vector<ContourPoint>>& outContours) const {
    if (depth > 8) return false;
    uint32_t gOff = 0, gLen = 0;
    if (!GetGlyphByteRange(glyphIndex, gOff, gLen)) return false;
    if (gLen == 0u) return true;  // 空白字形（如空格）

    int16_t numContours = 0;
    if (!ReadI16BE(data_, gOff, numContours)) return false;

    if (numContours >= 0) {
        if (numContours == 0) return true;
        const size_t endPtsBase = static_cast<size_t>(gOff) + 10u;
        std::vector<uint16_t> endPts(static_cast<size_t>(numContours));
        for (int16_t i = 0; i < numContours; ++i) {
            if (!ReadU16BE(data_, endPtsBase + static_cast<size_t>(i) * 2u,
                           endPts[static_cast<size_t>(i)])) {
                return false;
            }
        }
        const uint32_t numPoints = static_cast<uint32_t>(endPts.back()) + 1u;
        if (numPoints == 0u || numPoints > 16384u) return false;

        size_t cur = endPtsBase + static_cast<size_t>(numContours) * 2u;
        uint16_t instrLen = 0;
        if (!ReadU16BE(data_, cur, instrLen)) return false;
        cur += 2u + static_cast<size_t>(instrLen);
        if (cur > static_cast<size_t>(gOff) + gLen) return false;

        std::vector<uint8_t> flags(numPoints, 0u);
        for (uint32_t i = 0; i < numPoints;) {
            uint8_t fl = 0;
            if (!ReadU8(data_, cur++, fl)) return false;
            flags[i++] = fl;
            if ((fl & 0x08u) != 0u) {
                uint8_t rep = 0;
                if (!ReadU8(data_, cur++, rep)) return false;
                for (uint8_t r = 0; r < rep && i < numPoints; ++r) {
                    flags[i++] = fl;
                }
            }
        }

        std::vector<int32_t> xs(numPoints, 0);
        int32_t accX = 0;
        for (uint32_t i = 0; i < numPoints; ++i) {
            const uint8_t fl = flags[i];
            if ((fl & 0x02u) != 0u) {
                uint8_t dx = 0;
                if (!ReadU8(data_, cur++, dx)) return false;
                accX += ((fl & 0x10u) != 0u) ? static_cast<int32_t>(dx)
                                             : -static_cast<int32_t>(dx);
            } else if ((fl & 0x10u) == 0u) {
                int16_t dx = 0;
                if (!ReadI16BE(data_, cur, dx)) return false;
                cur += 2u;
                accX += static_cast<int32_t>(dx);
            }
            xs[i] = accX;
        }

        std::vector<int32_t> ys(numPoints, 0);
        int32_t accY = 0;
        for (uint32_t i = 0; i < numPoints; ++i) {
            const uint8_t fl = flags[i];
            if ((fl & 0x04u) != 0u) {
                uint8_t dy = 0;
                if (!ReadU8(data_, cur++, dy)) return false;
                accY += ((fl & 0x20u) != 0u) ? static_cast<int32_t>(dy)
                                             : -static_cast<int32_t>(dy);
            } else if ((fl & 0x20u) == 0u) {
                int16_t dy = 0;
                if (!ReadI16BE(data_, cur, dy)) return false;
                cur += 2u;
                accY += static_cast<int32_t>(dy);
            }
            ys[i] = accY;
        }

        uint32_t startPt = 0;
        for (uint16_t ep : endPts) {
            if (ep >= numPoints || ep < startPt) return false;
            std::vector<ContourPoint> contour;
            contour.reserve(static_cast<size_t>(ep - startPt + 1u));
            for (uint32_t p = startPt; p <= ep; ++p) {
                contour.push_back({static_cast<float>(xs[p]), static_cast<float>(ys[p]),
                                   (flags[p] & 0x01u) != 0u});
            }
            if (contour.size() >= 2u) {
                outContours.push_back(std::move(contour));
            }
            startPt = static_cast<uint32_t>(ep) + 1u;
        }
        return true;
    }

    // 复合字形（Compound Glyph）：递归拼接子部件并应用 2x2 仿射矩阵与位移
    size_t cur = static_cast<size_t>(gOff) + 10u;
    const size_t endLimit = static_cast<size_t>(gOff) + gLen;
    for (int iter = 0; iter < 64 && cur + 4u <= endLimit; ++iter) {
        uint16_t compFlags = 0, compGid = 0;
        if (!ReadU16BE(data_, cur, compFlags) || !ReadU16BE(data_, cur + 2u, compGid)) return false;
        cur += 4u;

        float dx = 0.0f, dy = 0.0f;
        const bool argsAreWords = (compFlags & 0x0001u) != 0u;
        const bool argsAreXY = (compFlags & 0x0002u) != 0u;
        if (argsAreWords) {
            int16_t a1 = 0, a2 = 0;
            if (!ReadI16BE(data_, cur, a1) || !ReadI16BE(data_, cur + 2u, a2)) return false;
            cur += 4u;
            if (argsAreXY) {
                dx = static_cast<float>(a1);
                dy = static_cast<float>(a2);
            }
        } else {
            uint8_t b1 = 0, b2 = 0;
            if (!ReadU8(data_, cur, b1) || !ReadU8(data_, cur + 1u, b2)) return false;
            cur += 2u;
            if (argsAreXY) {
                dx = static_cast<float>(static_cast<int8_t>(b1));
                dy = static_cast<float>(static_cast<int8_t>(b2));
            }
        }

        float m00 = 1.0f, m01 = 0.0f, m10 = 0.0f, m11 = 1.0f;
        if ((compFlags & 0x0008u) != 0u) {
            int16_t s = 0;
            if (!ReadI16BE(data_, cur, s)) return false;
            cur += 2u;
            m00 = m11 = static_cast<float>(s) / 16384.0f;
        } else if ((compFlags & 0x0040u) != 0u) {
            int16_t sx = 0, sy = 0;
            if (!ReadI16BE(data_, cur, sx) || !ReadI16BE(data_, cur + 2u, sy)) return false;
            cur += 4u;
            m00 = static_cast<float>(sx) / 16384.0f;
            m11 = static_cast<float>(sy) / 16384.0f;
        } else if ((compFlags & 0x0080u) != 0u) {
            int16_t xs = 0, s01 = 0, s10 = 0, ys = 0;
            if (!ReadI16BE(data_, cur, xs) || !ReadI16BE(data_, cur + 2u, s01) ||
                !ReadI16BE(data_, cur + 4u, s10) || !ReadI16BE(data_, cur + 6u, ys)) {
                return false;
            }
            cur += 8u;
            m00 = static_cast<float>(xs) / 16384.0f;
            m01 = static_cast<float>(s01) / 16384.0f;
            m10 = static_cast<float>(s10) / 16384.0f;
            m11 = static_cast<float>(ys) / 16384.0f;
        }

        std::vector<std::vector<ContourPoint>> subContours;
        if (ExtractGlyphContours(compGid, depth + 1, subContours)) {
            for (auto& sc : subContours) {
                for (auto& pt : sc) {
                    const float nx = m00 * pt.x + m10 * pt.y + dx;
                    const float ny = m01 * pt.x + m11 * pt.y + dy;
                    pt.x = nx;
                    pt.y = ny;
                }
                outContours.push_back(std::move(sc));
            }
        }
        if ((compFlags & 0x0020u) == 0u) break;  // MORE_COMPONENTS
    }
    return true;
}

void TrueTypeFont::FlattenContoursToSegments(
    const std::vector<std::vector<ContourPoint>>& contours,
    std::vector<Segment2D>& outSegments) {
    outSegments.clear();
    auto pushSeg = [&](float ax, float ay, float bx, float by) {
        const float dx = bx - ax;
        const float dy = by - ay;
        const float lenSq = dx * dx + dy * dy;
        if (lenSq < 1e-6f) return;
        outSegments.push_back({ax, ay, bx, by, dx, dy, 1.0f / lenSq});
    };

    auto pushQuadBezier = [&](float x0, float y0, float cx, float cy, float x1, float y1) {
        constexpr int kSteps = 4;
        float px = x0, py = y0;
        for (int s = 1; s <= kSteps; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(kSteps);
            const float u = 1.0f - t;
            const float nx = u * u * x0 + 2.0f * u * t * cx + t * t * x1;
            const float ny = u * u * y0 + 2.0f * u * t * cy + t * t * y1;
            pushSeg(px, py, nx, ny);
            px = nx;
            py = ny;
        }
    };

    for (const auto& contour : contours) {
        const size_t n = contour.size();
        if (n < 2u) continue;

        // 构造显式 on-curve 起点，优雅处理全 off-curve 与连续 off-curve 的 TrueType 隐式中点规则
        size_t firstOn = n;
        for (size_t i = 0; i < n; ++i) {
            if (contour[i].onCurve) {
                firstOn = i;
                break;
            }
        }

        float startX = 0.0f, startY = 0.0f;
        size_t startIdx = 0;
        if (firstOn < n) {
            startX = contour[firstOn].x;
            startY = contour[firstOn].y;
            startIdx = (firstOn + 1u) % n;
        } else {
            startX = 0.5f * (contour[n - 1u].x + contour[0].x);
            startY = 0.5f * (contour[n - 1u].y + contour[0].y);
            startIdx = 0;
        }

        float curX = startX, curY = startY;
        bool hasCtrl = false;
        float ctrlX = 0.0f, ctrlY = 0.0f;

        for (size_t step = 0; step < n; ++step) {
            const ContourPoint& p = contour[(startIdx + step) % n];
            if (p.onCurve) {
                if (hasCtrl) {
                    pushQuadBezier(curX, curY, ctrlX, ctrlY, p.x, p.y);
                    hasCtrl = false;
                } else {
                    pushSeg(curX, curY, p.x, p.y);
                }
                curX = p.x;
                curY = p.y;
            } else {
                if (hasCtrl) {
                    const float midX = 0.5f * (ctrlX + p.x);
                    const float midY = 0.5f * (ctrlY + p.y);
                    pushQuadBezier(curX, curY, ctrlX, ctrlY, midX, midY);
                    curX = midX;
                    curY = midY;
                }
                ctrlX = p.x;
                ctrlY = p.y;
                hasCtrl = true;
            }
        }
        if (hasCtrl) {
            pushQuadBezier(curX, curY, ctrlX, ctrlY, startX, startY);
        } else if (std::fabs(curX - startX) > 1e-4f || std::fabs(curY - startY) > 1e-4f) {
            pushSeg(curX, curY, startX, startY);
        }
    }
}

bool TrueTypeFont::RasterizeGlyphSdf(uint32_t glyphIndex, uint32_t cellSize, uint32_t padPixels,
                                     float sdfSpreadPx, uint8_t* outCellPixels,
                                     SdfGlyphMetrics& outMetrics) const {
    if (!loaded_ || !outCellPixels || cellSize < 8u || padPixels * 2u >= cellSize) return false;

    const float emHeight =
        std::max<float>(static_cast<float>(unitsPerEm_), static_cast<float>(ascent_ - descent_));
    int32_t advUnits = 0, lsbUnits = 0;
    GetHorizontalMetrics(glyphIndex, advUnits, lsbUnits);
    outMetrics.advanceEm = std::clamp(static_cast<float>(advUnits) / emHeight, 0.15f, 1.50f);
    outMetrics.fromTrueType = true;

    std::vector<std::vector<ContourPoint>> contours;
    if (!ExtractGlyphContours(glyphIndex, 0, contours)) {
        return false;
    }

    std::vector<Segment2D> segments;
    FlattenContoursToSegments(contours, segments);
    if (segments.empty()) {
        // 空白字符（如空格）：清零并保留精确水平步进
        std::memset(outCellPixels, 0, static_cast<size_t>(cellSize) * cellSize);
        outMetrics.hasVisiblePixels = false;
        outMetrics.quadX0 = outMetrics.quadY0 = outMetrics.quadX1 = outMetrics.quadY1 = 0.0f;
        return true;
    }

    float minX = std::numeric_limits<float>::max();
    float minY = std::numeric_limits<float>::max();
    float maxX = std::numeric_limits<float>::lowest();
    float maxY = std::numeric_limits<float>::lowest();
    for (const auto& s : segments) {
        minX = std::min({minX, s.ax, s.bx});
        minY = std::min({minY, s.ay, s.by});
        maxX = std::max({maxX, s.ax, s.bx});
        maxY = std::max({maxY, s.ay, s.by});
    }
    const float gw = std::max(1.0f, maxX - minX);
    const float gh = std::max(1.0f, maxY - minY);
    const float inner = static_cast<float>(cellSize - 2u * padPixels);
    const float scale = inner / std::max(gw, gh);
    const float offX = 0.5f * (static_cast<float>(cellSize) - gw * scale);
    const float offY = 0.5f * (static_cast<float>(cellSize) - gh * scale);

    // 将线段转换到单元像素空间（Y 轴向下：py = offY + (maxY - fy) * scale）
    struct PxSeg {
        float ax, ay, bx, by, dx, dy, invLenSq;
    };
    std::vector<PxSeg> pxSegs;
    pxSegs.reserve(segments.size());
    for (const auto& s : segments) {
        const float ax = offX + (s.ax - minX) * scale;
        const float ay = offY + (maxY - s.ay) * scale;
        const float bx = offX + (s.bx - minX) * scale;
        const float by = offY + (maxY - s.by) * scale;
        const float dx = bx - ax;
        const float dy = by - ay;
        const float lenSq = dx * dx + dy * dy;
        if (lenSq < 1e-8f) continue;
        pxSegs.push_back({ax, ay, bx, by, dx, dy, 1.0f / lenSq});
    }

    for (uint32_t y = 0; y < cellSize; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        uint8_t* row = outCellPixels + static_cast<size_t>(y) * cellSize;
        for (uint32_t x = 0; x < cellSize; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            float minDistSq = 1e9f;
            int winding = 0;
            for (const auto& s : pxSegs) {
                const float vx = px - s.ax;
                const float vy = py - s.ay;
                const float t = std::clamp((vx * s.dx + vy * s.dy) * s.invLenSq, 0.0f, 1.0f);
                const float cx = s.ax + s.dx * t - px;
                const float cy = s.ay + s.dy * t - py;
                const float dSq = cx * cx + cy * cy;
                if (dSq < minDistSq) minDistSq = dSq;

                // 非零环绕规则（半开区间防顶点重复计数，自动兼容 CW/CCW 外轮廓与孔洞）
                if ((s.ay <= py) != (s.by <= py)) {
                    const float xInt = s.ax + (py - s.ay) * s.dx / s.dy;
                    if (px < xInt) {
                        winding += (s.ay <= py) ? 1 : -1;
                    }
                }
            }
            const float distPx = std::sqrt(minDistSq);
            const float signedDist = (winding != 0) ? distPx : -distPx;
            row[x] = EncodeSdfByte(signedDist, sdfSpreadPx);
        }
    }

    // 与半纹素内缩 UV [0.5 .. cellSize - 0.5] 精确对应的字体基线对齐包围盒
    const float cellMinX = minX + (0.5f - offX) / scale;
    const float cellMaxX = minX + (static_cast<float>(cellSize) - 0.5f - offX) / scale;
    const float cellMaxY = maxY - (0.5f - offY) / scale;
    const float cellMinY = maxY - (static_cast<float>(cellSize) - 0.5f - offY) / scale;

    outMetrics.quadX0 = cellMinX / emHeight;
    outMetrics.quadX1 = cellMaxX / emHeight;
    outMetrics.quadY0 = (static_cast<float>(ascent_) - cellMaxY) / emHeight;
    outMetrics.quadY1 = (static_cast<float>(ascent_) - cellMinY) / emHeight;
    outMetrics.hasVisiblePixels = true;
    return true;
}

// ==================== SdfFontAtlas ====================

SdfFontAtlas::SdfFontAtlas(const SdfFontAtlasConfig& cfg) : cfg_(cfg) {
    cfg_.cellSize = std::max<uint32_t>(16u, cfg_.cellSize);
    cfg_.atlasSize = std::max<uint32_t>(cfg_.cellSize * 2u, cfg_.atlasSize);
    cfg_.padPixels = std::min<uint32_t>(cfg_.padPixels, cfg_.cellSize / 4u);
    cfg_.sdfSpreadPx = std::max(1.5f, cfg_.sdfSpreadPx);

    gridDim_ = cfg_.atlasSize / cfg_.cellSize;
    capacity_ = gridDim_ * gridDim_;
    pixels_.assign(static_cast<size_t>(cfg_.atlasSize) * cfg_.atlasSize, 0u);
    scratchCell_.assign(static_cast<size_t>(cfg_.cellSize) * cfg_.cellSize, 0u);
    slots_.resize(capacity_);
    codepointToSlot_.reserve(capacity_);
}

bool SdfFontAtlas::AddTrueTypeFontFromFile(const std::string& path) {
    auto font = std::make_unique<TrueTypeFont>();
    if (!font->LoadFromFile(path)) return false;
    loadedFontNames_.push_back(font->GetName());
    fonts_.push_back(std::move(font));
    return true;
}

bool SdfFontAtlas::AddTrueTypeFontFromMemory(std::vector<uint8_t> data, std::string debugName) {
    auto font = std::make_unique<TrueTypeFont>();
    if (!font->LoadFromMemory(std::move(data), std::move(debugName))) return false;
    loadedFontNames_.push_back(font->GetName());
    fonts_.push_back(std::move(font));
    return true;
}

uint32_t SdfFontAtlas::LoadDefaultSystemFonts() {
    uint32_t loaded = 0u;
    bool hasLatin = false;
    bool hasCjk = false;

    auto tryLoad = [&](const char* path) {
        auto font = std::make_unique<TrueTypeFont>();
        if (!font->LoadFromFile(path)) return;
        const bool fontHasLatin = (font->FindGlyphIndex('A') != 0u);
        const bool fontHasCjk = (font->FindGlyphIndex(0x4E2Du) != 0u);  // '中'
        if ((hasLatin && !fontHasCjk) || (hasCjk && !fontHasLatin)) return;
        loadedFontNames_.push_back(font->GetName());
        fonts_.push_back(std::move(font));
        hasLatin = hasLatin || fontHasLatin;
        hasCjk = hasCjk || fontHasCjk;
        ++loaded;
    };

    // 1. 项目可选内置字体优先
    tryLoad("engine/assets/fonts/default.ttf");
    tryLoad("engine/assets/fonts/NotoSansSC-Regular.ttf");

    // 2. Android / Linux 轻量化清晰拉丁主字体
    const char* kLatinCandidates[] = {
        "/system/fonts/RobotoStatic-Regular.ttf",
        "/system/fonts/Roboto-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    };
    for (const char* p : kLatinCandidates) {
        if (hasLatin) break;
        tryLoad(p);
    }

    // 3. Android / Linux 中文 CJK TrueType (glyf) 矢量字体（优先轻量 7.5MB 字体加速启动）
    const char* kCjkCandidates[] = {
        "/system/fonts/DroidSansMediumBBK.ttf",
        "/system/fonts/HYQiHei-50.ttf",
        "/system/fonts/DroidSansBoldBBK.ttf",
        "/system/fonts/DroidSansFallbackBBK.ttf",
        "/system/fonts/DroidSansFallback.ttf",
        "/system/fonts/NotoSansCJKsc-Regular.ttf",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    };
    for (const char* p : kCjkCandidates) {
        if (hasCjk) break;
        tryLoad(p);
    }

    return loaded;
}

void SdfFontAtlas::TouchSlot(uint32_t slotIdx) noexcept {
    if (slotIdx == lruHead_) return;
    LruSlot& s = slots_[slotIdx];
    // 从原双向链表位置摘除
    if (s.prev != kInvalidSlot) slots_[s.prev].next = s.next;
    if (s.next != kInvalidSlot) slots_[s.next].prev = s.prev;
    if (lruTail_ == slotIdx) lruTail_ = s.prev;

    // 插入链表头部（最近使用）
    s.prev = kInvalidSlot;
    s.next = lruHead_;
    if (lruHead_ != kInvalidSlot) {
        slots_[lruHead_].prev = slotIdx;
    } else {
        lruTail_ = slotIdx;
    }
    lruHead_ = slotIdx;
}

uint32_t SdfFontAtlas::AllocateOrEvictSlot() noexcept {
    if (nextFreeSlot_ < capacity_) {
        const uint32_t slotIdx = nextFreeSlot_++;
        LruSlot& s = slots_[slotIdx];
        s.prev = kInvalidSlot;
        s.next = lruHead_;
        if (lruHead_ != kInvalidSlot) {
            slots_[lruHead_].prev = slotIdx;
        } else {
            lruTail_ = slotIdx;
        }
        lruHead_ = slotIdx;
        ++activeCount_;
        return slotIdx;
    }

    // 图集已满：O(1) 淘汰 LRU 尾部最久未用槽位
    const uint32_t victim = lruTail_;
    if (slots_[victim].occupied) {
        codepointToSlot_.erase(slots_[victim].codepoint);
        ++evictionCount_;
    }
    TouchSlot(victim);
    return victim;
}

void SdfFontAtlas::RasterizeFallbackSdf(uint32_t codepoint, uint8_t* outCellPixels,
                                        SdfGlyphMetrics& outMetrics) const {
    const uint32_t cell = cfg_.cellSize;
    const float pad = static_cast<float>(cfg_.padPixels);
    const float inner = static_cast<float>(cell - 2u * cfg_.padPixels);
    outMetrics.fromTrueType = false;

    if (codepoint == ' ' || codepoint == '\t' || codepoint == '\n' || codepoint == '\r') {
        std::memset(outCellPixels, 0, static_cast<size_t>(cell) * cell);
        outMetrics.advanceEm = (codepoint == '\t') ? 1.2f : 0.35f;
        outMetrics.hasVisiblePixels = false;
        outMetrics.quadX0 = outMetrics.quadY0 = outMetrics.quadX1 = outMetrics.quadY1 = 0.0f;
        return;
    }

    if (codepoint >= 0x21u && codepoint <= 0x7Eu) {
        const uint8_t* rows = kFallbackAscii5x7[codepoint - 0x20u];
        const float stepX = inner / 5.0f;
        const float stepY = inner / 7.0f;
        const float stroke = 0.56f * std::min(stepX, stepY);

        for (uint32_t y = 0; y < cell; ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            uint8_t* dst = outCellPixels + static_cast<size_t>(y) * cell;
            for (uint32_t x = 0; x < cell; ++x) {
                const float px = static_cast<float>(x) + 0.5f;
                float bestOutDist = 1e6f;
                for (int ry = 0; ry < 7; ++ry) {
                    const uint8_t bits = rows[ry];
                    for (int rx = 0; rx < 5; ++rx) {
                        if ((bits & (0x10u >> rx)) == 0u) continue;
                        const float bx0 = pad + static_cast<float>(rx) * stepX;
                        const float by0 = pad + static_cast<float>(ry) * stepY;
                        const float d = DistToBox(px, py, bx0, by0, bx0 + stepX, by0 + stepY);
                        if (d < bestOutDist) bestOutDist = d;
                    }
                }
                const float signedDist = -(bestOutDist - stroke * 0.12f);
                dst[x] = EncodeSdfByte(signedDist, cfg_.sdfSpreadPx);
            }
        }
        outMetrics.advanceEm = 0.58f;
        outMetrics.quadX0 = -0.04f;
        outMetrics.quadX1 = 0.58f;
        outMetrics.quadY0 = 0.08f;
        outMetrics.quadY1 = 0.94f;
        outMetrics.hasVisiblePixels = true;
        return;
    }

    // 非 ASCII / CJK 无系统字体回退：基于码点哈希生成唯一、锐利的矢量笔画 SDF
    const uint32_t h = codepoint * 2654435761u;
    struct StrokeSeg {
        float x0, y0, x1, y1;
    };
    std::vector<StrokeSeg> strokes;
    strokes.reserve(7);
    const float p0 = pad + inner * 0.12f;
    const float p1 = pad + inner * 0.88f;
    const float pm = pad + inner * 0.50f;
    // 顶部横画与中轴竖画保证汉字视觉均衡，再按码点位模式叠加独特笔画
    strokes.push_back({p0, pad + inner * 0.18f, p1, pad + inner * 0.18f});
    strokes.push_back({pm, pad + inner * 0.12f, pm, pad + inner * 0.88f});
    if ((h & 1u) != 0u) strokes.push_back({p0, pm, p1, pm});
    if ((h & 2u) != 0u) strokes.push_back({p0, pad + inner * 0.82f, p1, pad + inner * 0.82f});
    if ((h & 4u) != 0u) strokes.push_back({p0 + inner * 0.14f, pad + inner * 0.30f, p0 + inner * 0.14f, pad + inner * 0.78f});
    if ((h & 8u) != 0u) strokes.push_back({p1 - inner * 0.14f, pad + inner * 0.30f, p1 - inner * 0.14f, pad + inner * 0.78f});
    if ((h & 16u) != 0u) strokes.push_back({pm, pm, p0, p1});
    if ((h & 32u) != 0u) strokes.push_back({pm, pm, p1, p1});

    const float halfThickness = std::max(1.1f, inner * 0.055f);
    for (uint32_t y = 0; y < cell; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        uint8_t* dst = outCellPixels + static_cast<size_t>(y) * cell;
        for (uint32_t x = 0; x < cell; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            float minDist = 1e6f;
            for (const auto& s : strokes) {
                minDist = std::min(minDist, DistToSegment(px, py, s.x0, s.y0, s.x1, s.y1));
            }
            dst[x] = EncodeSdfByte(halfThickness - minDist, cfg_.sdfSpreadPx);
        }
    }
    const bool wide = IsWideCjkCodepoint(codepoint);
    outMetrics.advanceEm = wide ? 0.96f : 0.68f;
    outMetrics.quadX0 = 0.0f;
    outMetrics.quadX1 = wide ? 0.94f : 0.66f;
    outMetrics.quadY0 = 0.06f;
    outMetrics.quadY1 = 0.96f;
    outMetrics.hasVisiblePixels = true;
}

void SdfFontAtlas::WriteCellToAtlas(uint32_t slotIdx, const uint8_t* cellPixels,
                                    SdfGlyphMetrics& metrics) {
    const uint32_t col = slotIdx % gridDim_;
    const uint32_t row = slotIdx / gridDim_;
    const uint32_t dstX = col * cfg_.cellSize;
    const uint32_t dstY = row * cfg_.cellSize;

    for (uint32_t y = 0; y < cfg_.cellSize; ++y) {
        uint8_t* dstRow =
            pixels_.data() + static_cast<size_t>(dstY + y) * cfg_.atlasSize + dstX;
        std::memcpy(dstRow, cellPixels + static_cast<size_t>(y) * cfg_.cellSize, cfg_.cellSize);
    }

    const float invSize = 1.0f / static_cast<float>(cfg_.atlasSize);
    metrics.slotIndex = slotIdx;
    metrics.u0 = (static_cast<float>(dstX) + 0.5f) * invSize;
    metrics.v0 = (static_cast<float>(dstY) + 0.5f) * invSize;
    metrics.u1 = (static_cast<float>(dstX + cfg_.cellSize) - 0.5f) * invSize;
    metrics.v1 = (static_cast<float>(dstY + cfg_.cellSize) - 0.5f) * invSize;

    dirty_ = true;
    ++revision_;
}

const SdfGlyphMetrics& SdfFontAtlas::AcquireGlyph(uint32_t codepoint) {
    auto it = codepointToSlot_.find(codepoint);
    if (it != codepointToSlot_.end()) {
        ++cacheHits_;
        TouchSlot(it->second);
        return slots_[it->second].metrics;
    }

    ++cacheMisses_;
    const uint32_t slotIdx = AllocateOrEvictSlot();
    LruSlot& slot = slots_[slotIdx];
    slot.codepoint = codepoint;
    slot.occupied = true;
    slot.metrics = SdfGlyphMetrics{};
    slot.metrics.codepoint = codepoint;
    codepointToSlot_[codepoint] = slotIdx;

    bool rasterized = false;
    for (const auto& font : fonts_) {
        const uint32_t gid = font->FindGlyphIndex(codepoint);
        if (gid != 0u) {
            if (font->RasterizeGlyphSdf(gid, cfg_.cellSize, cfg_.padPixels, cfg_.sdfSpreadPx,
                                        scratchCell_.data(), slot.metrics)) {
                rasterized = true;
                break;
            }
        }
    }
    if (!rasterized) {
        RasterizeFallbackSdf(codepoint, scratchCell_.data(), slot.metrics);
    }

    WriteCellToAtlas(slotIdx, scratchCell_.data(), slot.metrics);
    return slot.metrics;
}

void SdfFontAtlas::PreloadUtf8(std::string_view utf8) {
    size_t pos = 0;
    while (pos < utf8.size()) {
        const uint32_t cp = DecodeUtf8Next(utf8, pos);
        if (cp != 0u) {
            (void)AcquireGlyph(cp);
        }
    }
}

TextExtent SdfFontAtlas::MeasureText(std::string_view utf8, float pixelHeight) {
    if (utf8.empty() || pixelHeight <= 0.0f) return {0.0f, std::max(0.0f, pixelHeight)};
    float width = 0.0f;
    size_t pos = 0;
    while (pos < utf8.size()) {
        const uint32_t cp = DecodeUtf8Next(utf8, pos);
        if (cp == 0u || cp == '\r' || cp == '\n') continue;
        const SdfGlyphMetrics& g = AcquireGlyph(cp);
        width += g.advanceEm * pixelHeight;
    }
    return {width, pixelHeight};
}

float SdfFontAtlas::EmitTextVertices(std::string_view utf8, float x, float y, float pixelHeight,
                                     float r, float g, float b, float a,
                                     std::vector<renderer::passes::HudVertex>& outVerts) {
    if (utf8.empty() || pixelHeight <= 0.0f) return x;
    float penX = x;
    size_t pos = 0;
    while (pos < utf8.size()) {
        const uint32_t cp = DecodeUtf8Next(utf8, pos);
        if (cp == 0u || cp == '\r' || cp == '\n') continue;
        const SdfGlyphMetrics& gm = AcquireGlyph(cp);
        if (gm.hasVisiblePixels) {
            const float x0 = penX + gm.quadX0 * pixelHeight;
            const float y0 = y + gm.quadY0 * pixelHeight;
            const float x1 = penX + gm.quadX1 * pixelHeight;
            const float y1 = y + gm.quadY1 * pixelHeight;
            // 负 U 编码激活 hud_sdf.frag 的 fwidth 抗锯齿 SDF 采样路径，与旧位图/纯色面板共处单 DrawCall
            const float nu0 = -gm.u0;
            const float nu1 = -gm.u1;
            outVerts.push_back({x0, y0, nu0, gm.v0, r, g, b, a});
            outVerts.push_back({x1, y0, nu1, gm.v0, r, g, b, a});
            outVerts.push_back({x1, y1, nu1, gm.v1, r, g, b, a});
            outVerts.push_back({x0, y0, nu0, gm.v0, r, g, b, a});
            outVerts.push_back({x1, y1, nu1, gm.v1, r, g, b, a});
            outVerts.push_back({x0, y1, nu0, gm.v1, r, g, b, a});
        }
        penX += gm.advanceEm * pixelHeight;
    }
    return penX;
}

SdfFontAtlasStats SdfFontAtlas::GetStats() const noexcept {
    SdfFontAtlasStats s{};
    s.atlasSize = cfg_.atlasSize;
    s.cellSize = cfg_.cellSize;
    s.capacity = capacity_;
    s.activeGlyphs = activeCount_;
    s.loadedTrueTypeFonts = static_cast<uint32_t>(fonts_.size());
    s.cacheHits = cacheHits_;
    s.cacheMisses = cacheMisses_;
    s.evictionCount = evictionCount_;
    s.revision = revision_;
    return s;
}

}  // namespace engine::ui
