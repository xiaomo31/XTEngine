#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "engine/rhi/platform/window_host.h"

namespace rhi::platform {

enum class ColorSpace : uint32_t {
    SrgbNonLinear = 0,
    Hdr10St2084,        // BT.2020 + PQ
    ExtendedSrgbLinear  // scRGB (FP16)
};

struct DisplayModeInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t refreshRateMhz = 60000;  // 毫赫兹（如 59940 表示 59.94Hz，144000 表示 144Hz）
    ColorSpace colorSpace = ColorSpace::SrgbNonLinear;
};

struct DisplayInfo {
    uint32_t displayIndex = 0;
    const char* name = "";
    int32_t desktopX = 0;
    int32_t desktopY = 0;
    uint32_t currentWidth = 0;
    uint32_t currentHeight = 0;
    uint32_t currentRefreshRateMhz = 60000;
    float dpiScale = 1.0f;
    bool hdrSupported = false;
    bool isPrimary = false;
};

class DisplayManager {
public:
    virtual ~DisplayManager() = default;

    // 两段式查询：out 为空时将总数写入 *outCount 并返回 Ok
    [[nodiscard]] virtual Result EnumerateDisplays(std::span<DisplayInfo> out,
                                                   uint32_t* outCount) const = 0;

    [[nodiscard]] virtual Result EnumerateDisplayModes(uint32_t displayIndex,
                                                       std::span<DisplayModeInfo> out,
                                                       uint32_t* outCount) const = 0;

    // 仅在 ExclusiveFullscreen 或直出 DRM/KMS 模式下生效；Borderless/Windowed 返回 Unsupported
    [[nodiscard]] virtual Result SetExclusiveDisplayMode(WindowHost& window,
                                                         const DisplayModeInfo& mode) = 0;

    // 热插拔断开模拟与回退验证：若断开全屏所在副屏，自动回退至主屏窗口模式并标记 Resize
    virtual void SimulateDisplayDisconnect(uint32_t displayIndex,
                                           WindowHost* activeWindow = nullptr) = 0;
};

[[nodiscard]] Result CreateDisplayManager(std::unique_ptr<DisplayManager>& out);

}  // namespace rhi::platform
