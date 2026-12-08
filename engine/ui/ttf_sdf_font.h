#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/renderer/passes/debug_hud_pass.h"

namespace engine::ui {

// 安全 UTF-8 单码点解码器：遇到截断、过长编码、代理区或越界字节时推进 1 字节并返回 U+FFFD，永不越界或死循环
uint32_t DecodeUtf8Next(std::string_view utf8, size_t& cursor) noexcept;

// 将 UTF-8 字符串解码为 Unicode 码点列表
std::vector<uint32_t> DecodeUtf8All(std::string_view utf8);

struct SdfGlyphMetrics {
    uint32_t codepoint = 0;
    uint32_t slotIndex = 0;
    // 图集归一化 UV [0, 1]（已内缩半纹素防双线性渗色；发往着色器时对 U 取负以激活 SDF 分支）
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
    // 相对于 pixelHeight (1.0 em) 的字形渲染包围盒偏移（原点在行顶、笔头 X 处）
    float quadX0 = 0.0f;
    float quadY0 = 0.0f;
    float quadX1 = 0.0f;
    float quadY1 = 0.0f;
    float advanceEm = 0.55f;
    bool hasVisiblePixels = false;
    bool fromTrueType = false;
};

struct SdfFontAtlasConfig {
    uint32_t atlasSize = 1024;  // 默认 1024x1024 R8Unorm 图集（32px 槽位下共 1024 槽，测试可缩小至 128 验证 LRU 淘汰）
    uint32_t cellSize = 32;     // 单字形 SDF 栅格单元尺寸（像素）
    uint32_t padPixels = 4;     // 单元四周 SDF 扩散留白（像素）
    float sdfSpreadPx = 3.0f;   // 距离场 ±3px 映射到 [0, 1]（兼顾细笔画汉字 R8Unorm 量化精度与抗锯齿过渡）
};

struct SdfFontAtlasStats {
    uint32_t atlasSize = 0;
    uint32_t cellSize = 0;
    uint32_t capacity = 0;
    uint32_t activeGlyphs = 0;
    uint32_t loadedTrueTypeFonts = 0;
    uint64_t cacheHits = 0;
    uint64_t cacheMisses = 0;
    uint64_t evictionCount = 0;
    uint64_t revision = 0;
};

struct TextExtent {
    float width = 0.0f;
    float height = 0.0f;
};

// 零外部依赖纯 C++20 TrueType (SFNT glyf + loca + cmap 4/12 + hmtx) 矢量字体解析与 SDF 栅格化器
class TrueTypeFont {
public:
    TrueTypeFont() = default;
    ~TrueTypeFont() = default;

    [[nodiscard]] bool LoadFromMemory(std::vector<uint8_t> data, std::string debugName = {});
    [[nodiscard]] bool LoadFromFile(const std::string& path);

    bool IsLoaded() const noexcept { return loaded_; }
    const std::string& GetName() const noexcept { return name_; }
    uint16_t GetUnitsPerEm() const noexcept { return unitsPerEm_; }
    int16_t GetAscent() const noexcept { return ascent_; }
    int16_t GetDescent() const noexcept { return descent_; }
    uint16_t GetNumGlyphs() const noexcept { return numGlyphs_; }

    // 查询 Unicode 码点对应的字形索引（0 表示缺失/.notdef）
    uint32_t FindGlyphIndex(uint32_t codepoint) const noexcept;

    // 查询水平排布度量（字体设计单位）
    void GetHorizontalMetrics(uint32_t glyphIndex, int32_t& outAdvanceWidth,
                              int32_t& outLeftSideBearing) const noexcept;

    // 将指定 glyphIndex 栅格化到 cellSize x cellSize 的 R8Unorm SDF 缓冲（0.5 = 轮廓边缘）
    bool RasterizeGlyphSdf(uint32_t glyphIndex, uint32_t cellSize, uint32_t padPixels,
                           float sdfSpreadPx, uint8_t* outCellPixels,
                           SdfGlyphMetrics& outMetrics) const;

private:
    struct ContourPoint {
        float x = 0.0f;
        float y = 0.0f;
        bool onCurve = true;
    };
    struct Segment2D {
        float ax = 0.0f;
        float ay = 0.0f;
        float bx = 0.0f;
        float by = 0.0f;
        float dx = 0.0f;
        float dy = 0.0f;
        float invLenSq = 0.0f;
    };

    bool ParseFontAtOffset(uint32_t sfntOffset);
    bool FindTable(uint32_t sfntOffset, uint32_t tag, uint32_t& outOffset,
                   uint32_t& outLength) const noexcept;
    bool GetGlyphByteRange(uint32_t glyphIndex, uint32_t& outOffset,
                           uint32_t& outLength) const noexcept;
    bool ExtractGlyphContours(uint32_t glyphIndex, int depth,
                              std::vector<std::vector<ContourPoint>>& outContours) const;
    static void FlattenContoursToSegments(const std::vector<std::vector<ContourPoint>>& contours,
                                          std::vector<Segment2D>& outSegments);

    std::vector<uint8_t> data_;
    std::string name_;
    bool loaded_ = false;

    uint32_t headOff_ = 0, headLen_ = 0;
    uint32_t maxpOff_ = 0, maxpLen_ = 0;
    uint32_t hheaOff_ = 0, hheaLen_ = 0;
    uint32_t hmtxOff_ = 0, hmtxLen_ = 0;
    uint32_t cmapOff_ = 0, cmapLen_ = 0;
    uint32_t locaOff_ = 0, locaLen_ = 0;
    uint32_t glyfOff_ = 0, glyfLen_ = 0;

    uint32_t cmapFormat12Off_ = 0;
    uint32_t cmapFormat4Off_ = 0;

    uint16_t unitsPerEm_ = 1000;
    int16_t ascent_ = 800;
    int16_t descent_ = -200;
    int16_t lineGap_ = 0;
    int16_t indexToLocFormat_ = 0;
    uint16_t numGlyphs_ = 0;
    uint16_t numberOfHMetrics_ = 0;
};

// 动态 LRU R8Unorm SDF 矢量字形图集（支持多字体回退链：拉丁 + 中日韩 CJK + 内置程序化 SDF 兜底）
class SdfFontAtlas {
public:
    explicit SdfFontAtlas(const SdfFontAtlasConfig& cfg = {});
    ~SdfFontAtlas() = default;

    // 挂载 TrueType 字体至回退链尾部（优先顺序按挂载先后）
    bool AddTrueTypeFontFromFile(const std::string& path);
    bool AddTrueTypeFontFromMemory(std::vector<uint8_t> data, std::string debugName = {});

    // 自动探测 Android / Linux 系统 TrueType 拉丁与中文字体（无系统字体时仍可无缝使用内置矢量 SDF 回退）
    uint32_t LoadDefaultSystemFonts();

    // 获取或动态栅格化指定码点的 SDF 字形（O(1) LRU 命中提升 / 满容自动淘汰最久未用槽位）
    const SdfGlyphMetrics& AcquireGlyph(uint32_t codepoint);

    // 预热 UTF-8 字符串中的全部字符至图集
    void PreloadUtf8(std::string_view utf8);

    // 精确度量单行 UTF-8 文本在给定像素字号下的显示宽高
    TextExtent MeasureText(std::string_view utf8, float pixelHeight);

    // 生成与 DebugHudPass 单 DrawCall 兼容的 SDF 文本顶点（对 U 坐标取负激活 hud_sdf.frag 的 fwidth 抗锯齿路径）
    float EmitTextVertices(std::string_view utf8, float x, float y, float pixelHeight,
                           float r, float g, float b, float a,
                           std::vector<renderer::passes::HudVertex>& outVerts);

    uint32_t GetAtlasSize() const noexcept { return cfg_.atlasSize; }
    uint32_t GetCellSize() const noexcept { return cfg_.cellSize; }
    std::span<const uint8_t> GetPixels() const noexcept { return pixels_; }
    bool IsDirty() const noexcept { return dirty_; }
    void ClearDirty() noexcept { dirty_ = false; }
    uint64_t GetRevision() const noexcept { return revision_; }
    SdfFontAtlasStats GetStats() const noexcept;
    const std::vector<std::string>& GetLoadedFontNames() const noexcept { return loadedFontNames_; }

private:
    static constexpr uint32_t kInvalidSlot = UINT32_MAX;

    struct LruSlot {
        uint32_t codepoint = 0;
        bool occupied = false;
        uint32_t prev = kInvalidSlot;
        uint32_t next = kInvalidSlot;
        SdfGlyphMetrics metrics{};
    };

    void TouchSlot(uint32_t slotIdx) noexcept;
    uint32_t AllocateOrEvictSlot() noexcept;
    void RasterizeFallbackSdf(uint32_t codepoint, uint8_t* outCellPixels,
                              SdfGlyphMetrics& outMetrics) const;
    void WriteCellToAtlas(uint32_t slotIdx, const uint8_t* cellPixels, SdfGlyphMetrics& metrics);

    SdfFontAtlasConfig cfg_{};
    uint32_t gridDim_ = 32;
    uint32_t capacity_ = 1024;
    std::vector<uint8_t> pixels_;
    std::vector<uint8_t> scratchCell_;
    std::vector<LruSlot> slots_;
    std::unordered_map<uint32_t, uint32_t> codepointToSlot_;

    uint32_t lruHead_ = kInvalidSlot;  // 最近使用
    uint32_t lruTail_ = kInvalidSlot;  // 最久未用（优先淘汰）
    uint32_t nextFreeSlot_ = 0;
    uint32_t activeCount_ = 0;

    uint64_t cacheHits_ = 0;
    uint64_t cacheMisses_ = 0;
    uint64_t evictionCount_ = 0;
    uint64_t revision_ = 0;
    bool dirty_ = false;

    std::vector<std::unique_ptr<TrueTypeFont>> fonts_;
    std::vector<std::string> loadedFontNames_;
};

}  // namespace engine::ui
