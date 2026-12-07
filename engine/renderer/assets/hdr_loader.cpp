#include "engine/renderer/assets/hdr_loader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace renderer::assets {
namespace {

void RgbeToLinearRgb(uint8_t r, uint8_t g, uint8_t b, uint8_t e, float outRgb[3]) noexcept {
    if (e == 0u) {
        outRgb[0] = outRgb[1] = outRgb[2] = 0.0f;
        return;
    }
    const float scale = std::ldexp(1.0f, static_cast<int>(e) - 136);  // 2^(e - 128) / 256
    outRgb[0] = (static_cast<float>(r) + 0.5f) * scale;
    outRgb[1] = (static_cast<float>(g) + 0.5f) * scale;
    outRgb[2] = (static_cast<float>(b) + 0.5f) * scale;
}

void LinearRgbToRgbe(float r, float g, float b, uint8_t outRgbe[4]) noexcept {
    r = std::max(0.0f, r);
    g = std::max(0.0f, g);
    b = std::max(0.0f, b);
    const float v = std::max(r, std::max(g, b));
    if (v < 1e-32f || !std::isfinite(v)) {
        outRgbe[0] = outRgbe[1] = outRgbe[2] = outRgbe[3] = 0u;
        return;
    }
    int exp = 0;
    const float mant = std::frexp(v, &exp);  // v = mant * 2^exp, mant in [0.5, 1.0)
    const float scale = (mant * 256.0f) / v;
    const int biased = std::clamp(exp + 128, 1, 255);
    outRgbe[0] = static_cast<uint8_t>(std::clamp(static_cast<int>(r * scale), 0, 255));
    outRgbe[1] = static_cast<uint8_t>(std::clamp(static_cast<int>(g * scale), 0, 255));
    outRgbe[2] = static_cast<uint8_t>(std::clamp(static_cast<int>(b * scale), 0, 255));
    outRgbe[3] = static_cast<uint8_t>(biased);
}

void EncodeRleChannel(const uint8_t* src, uint32_t count, std::vector<uint8_t>& out) {
    uint32_t i = 0;
    while (i < count) {
        // 探测连续相同字节长度（>= 4 字节才启用 RLE 压缩）
        uint32_t runLen = 1;
        while (i + runLen < count && runLen < 127u && src[i + runLen] == src[i]) {
            ++runLen;
        }
        if (runLen >= 4u) {
            out.push_back(static_cast<uint8_t>(128u + runLen));
            out.push_back(src[i]);
            i += runLen;
        } else {
            uint32_t litStart = i;
            uint32_t litLen = 0;
            while (i < count && litLen < 128u) {
                uint32_t nextRun = 1;
                while (i + nextRun < count && nextRun < 4u && src[i + nextRun] == src[i]) {
                    ++nextRun;
                }
                if (nextRun >= 4u && litLen > 0u) {
                    break;
                }
                ++i;
                ++litLen;
            }
            out.push_back(static_cast<uint8_t>(litLen));
            out.insert(out.end(), src + litStart, src + litStart + litLen);
        }
    }
}

}  // namespace

uint16_t Float32ToFloat16(float value) noexcept {
    if (!std::isfinite(value)) {
        return std::isnan(value) ? 0x7E00u : (value < 0.0f ? 0xFC00u : 0x7C00u);
    }
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x7FFFFFu;

    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant |= 0x800000u;
        const uint32_t shift = static_cast<uint32_t>(14 - exp);
        return static_cast<uint16_t>(sign | (mant >> shift));
    }
    if (exp >= 31) {
        // 钳制到半精度最大有限值 65504.0 避免 HDR 太阳过曝产生 Inf/NaN
        return static_cast<uint16_t>(sign | 0x7BFFu);
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

std::vector<uint16_t> PackRgba32fToRgba16f(const LoadedHdrImage& image) {
    std::vector<uint16_t> out(image.rgba32f.size());
    for (size_t i = 0; i < image.rgba32f.size(); ++i) {
        out[i] = Float32ToFloat16(image.rgba32f[i]);
    }
    return out;
}

rhi::Result LoadRadianceHdrFromMemory(std::span<const uint8_t> bytes, LoadedHdrImage& outImage) {
    outImage = {};
    if (bytes.size() < 16) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "HDR buffer too small");
    }

    size_t pos = 0;
    auto readLine = [&](std::string& line) -> bool {
        line.clear();
        if (pos >= bytes.size()) return false;
        while (pos < bytes.size()) {
            const char c = static_cast<char>(bytes[pos++]);
            if (c == '\n') break;
            if (c != '\r') line.push_back(c);
        }
        return true;
    };

    std::string headerLine;
    if (!readLine(headerLine) ||
        (headerLine.rfind("#?RADIANCE", 0) != 0 && headerLine.rfind("#?RGBE", 0) != 0)) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "Invalid Radiance HDR magic header");
    }

    bool validFormat = false;
    while (readLine(headerLine)) {
        if (headerLine.empty()) {
            break;  // 头部以空行结束
        }
        if (headerLine.find("FORMAT=32-bit_rle_rgbe") != std::string::npos) {
            validFormat = true;
        }
    }
    (void)validFormat;  // 部分工具生成文件省略 FORMAT 行，默认按 32-bit RGBE 处理

    std::string resLine;
    if (!readLine(resLine)) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "Missing Radiance HDR resolution line");
    }

    uint32_t width = 0;
    uint32_t height = 0;
    bool flipY = false;
    bool flipX = false;
    {
        std::istringstream iss(resLine);
        std::string aAxis, bAxis;
        uint32_t aVal = 0, bVal = 0;
        if (!(iss >> aAxis >> aVal >> bAxis >> bVal)) {
            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                        "Malformed Radiance HDR resolution string");
        }
        if ((aAxis == "-Y" || aAxis == "+Y") && (bAxis == "+X" || bAxis == "-X")) {
            height = aVal;
            width = bVal;
            flipY = (aAxis == "+Y");
            flipX = (bAxis == "-X");
        } else {
            return rhi::Result::Failure(rhi::ErrorCode::Unsupported,
                                        "Unsupported Radiance HDR axis orientation");
        }
    }

    if (width == 0 || height == 0 || width > 8192 || height > 4096) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "Invalid Radiance HDR dimensions");
    }

    outImage.width = width;
    outImage.height = height;
    outImage.rgba32f.resize(static_cast<size_t>(width) * height * 4u, 0.0f);

    std::vector<uint8_t> scanline(static_cast<size_t>(width) * 4u);
    for (uint32_t y = 0; y < height; ++y) {
        if (pos + 4 > bytes.size()) {
            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                        "Truncated Radiance HDR scanline");
        }

        const uint8_t b0 = bytes[pos];
        const uint8_t b1 = bytes[pos + 1];
        const uint8_t b2 = bytes[pos + 2];
        const uint8_t b3 = bytes[pos + 3];

        const bool isNewRle = (b0 == 2u && b1 == 2u && (b2 & 0x80u) == 0u &&
                               ((static_cast<uint32_t>(b2) << 8) | b3) == width && width >= 8u &&
                               width <= 32767u);
        if (isNewRle) {
            pos += 4;
            for (uint32_t ch = 0; ch < 4u; ++ch) {
                uint32_t x = 0;
                while (x < width) {
                    if (pos >= bytes.size()) {
                        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                                    "Truncated Radiance HDR RLE stream");
                    }
                    const uint8_t code = bytes[pos++];
                    if (code > 128u) {
                        const uint32_t run = static_cast<uint32_t>(code) - 128u;
                        if (pos >= bytes.size() || x + run > width) {
                            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                                        "Corrupted Radiance HDR RLE run");
                        }
                        const uint8_t val = bytes[pos++];
                        for (uint32_t k = 0; k < run; ++k) {
                            scanline[static_cast<size_t>(x + k) * 4u + ch] = val;
                        }
                        x += run;
                    } else {
                        const uint32_t count = static_cast<uint32_t>(code);
                        if (count == 0u || pos + count > bytes.size() || x + count > width) {
                            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                                        "Corrupted Radiance HDR RLE literal");
                        }
                        for (uint32_t k = 0; k < count; ++k) {
                            scanline[static_cast<size_t>(x + k) * 4u + ch] = bytes[pos++];
                        }
                        x += count;
                    }
                }
            }
        } else {
            // 未压缩或旧式 RLE 扫描线
            uint32_t x = 0;
            uint32_t rleShift = 0;
            while (x < width) {
                if (pos + 4 > bytes.size()) {
                    return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                                "Truncated uncompressed Radiance HDR scanline");
                }
                const uint8_t r = bytes[pos++];
                const uint8_t g = bytes[pos++];
                const uint8_t b = bytes[pos++];
                const uint8_t e = bytes[pos++];
                if (r == 1u && g == 1u && b == 1u && x > 0u) {
                    const uint32_t count = static_cast<uint32_t>(e) << rleShift;
                    if (x + count > width) {
                        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                                    "Corrupted legacy Radiance HDR RLE run");
                    }
                    const uint8_t pr = scanline[(x - 1u) * 4u + 0];
                    const uint8_t pg = scanline[(x - 1u) * 4u + 1];
                    const uint8_t pb = scanline[(x - 1u) * 4u + 2];
                    const uint8_t pe = scanline[(x - 1u) * 4u + 3];
                    for (uint32_t k = 0; k < count; ++k) {
                        scanline[(x + k) * 4u + 0] = pr;
                        scanline[(x + k) * 4u + 1] = pg;
                        scanline[(x + k) * 4u + 2] = pb;
                        scanline[(x + k) * 4u + 3] = pe;
                    }
                    x += count;
                    rleShift += 8u;
                } else {
                    scanline[x * 4u + 0] = r;
                    scanline[x * 4u + 1] = g;
                    scanline[x * 4u + 2] = b;
                    scanline[x * 4u + 3] = e;
                    ++x;
                    rleShift = 0;
                }
            }
        }

        const uint32_t dstY = flipY ? (height - 1u - y) : y;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t dstX = flipX ? (width - 1u - x) : x;
            float rgb[3];
            RgbeToLinearRgb(scanline[x * 4u + 0], scanline[x * 4u + 1], scanline[x * 4u + 2],
                            scanline[x * 4u + 3], rgb);
            const size_t dstOff = (static_cast<size_t>(dstY) * width + dstX) * 4u;
            outImage.rgba32f[dstOff + 0] = rgb[0];
            outImage.rgba32f[dstOff + 1] = rgb[1];
            outImage.rgba32f[dstOff + 2] = rgb[2];
            outImage.rgba32f[dstOff + 3] = 1.0f;
        }
    }

    return rhi::Result::Success();
}

rhi::Result LoadRadianceHdrFromFile(const std::string& filePath, LoadedHdrImage& outImage) {
    std::ifstream ifs(filePath, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "Failed to open HDR file: " + filePath);
    }
    const std::streamsize sz = ifs.tellg();
    if (sz <= 0) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "Empty HDR file: " + filePath);
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), sz)) {
        return rhi::Result::Failure(rhi::ErrorCode::InternalError,
                                    "Failed to read HDR file: " + filePath);
    }
    return LoadRadianceHdrFromMemory(raw, outImage);
}

rhi::Result EncodeRadianceHdrToMemory(const LoadedHdrImage& image, std::vector<uint8_t>& outBytes,
                                      bool useRle) {
    outBytes.clear();
    if (image.width == 0 || image.height == 0 ||
        image.rgba32f.size() < static_cast<size_t>(image.width) * image.height * 4u) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "Invalid HDR image to encode");
    }

    char header[128]{};
    const int hdrLen = std::snprintf(
        header, sizeof(header), "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %u +X %u\n",
        image.height, image.width);
    outBytes.insert(outBytes.end(), reinterpret_cast<const uint8_t*>(header),
                    reinterpret_cast<const uint8_t*>(header) + hdrLen);

    const bool doNewRle = useRle && image.width >= 8u && image.width <= 32767u;
    std::vector<uint8_t> chBuf(image.width);

    for (uint32_t y = 0; y < image.height; ++y) {
        if (doNewRle) {
            outBytes.push_back(2u);
            outBytes.push_back(2u);
            outBytes.push_back(static_cast<uint8_t>((image.width >> 8) & 0xFFu));
            outBytes.push_back(static_cast<uint8_t>(image.width & 0xFFu));
            std::vector<uint8_t> rowRgbe(static_cast<size_t>(image.width) * 4u);
            for (uint32_t x = 0; x < image.width; ++x) {
                const size_t o = (static_cast<size_t>(y) * image.width + x) * 4u;
                LinearRgbToRgbe(image.rgba32f[o + 0], image.rgba32f[o + 1], image.rgba32f[o + 2],
                                &rowRgbe[x * 4u]);
            }
            for (uint32_t ch = 0; ch < 4u; ++ch) {
                for (uint32_t x = 0; x < image.width; ++x) {
                    chBuf[x] = rowRgbe[x * 4u + ch];
                }
                EncodeRleChannel(chBuf.data(), image.width, outBytes);
            }
        } else {
            for (uint32_t x = 0; x < image.width; ++x) {
                const size_t o = (static_cast<size_t>(y) * image.width + x) * 4u;
                uint8_t rgbe[4];
                LinearRgbToRgbe(image.rgba32f[o + 0], image.rgba32f[o + 1], image.rgba32f[o + 2],
                                rgbe);
                outBytes.insert(outBytes.end(), rgbe, rgbe + 4);
            }
        }
    }
    return rhi::Result::Success();
}

}  // namespace renderer::assets
