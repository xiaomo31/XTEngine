#pragma once

#include <cstdint>
#include <memory>

#include "engine/rhi/platform/window_host.h"

namespace rhi::platform {

struct PowerAndDisplayPolicy {
    bool preventScreensaver = true;   // 防止运行期屏保弹出
    bool preventSystemSleep = true;   // 防止长时间手柄操作或过场动画期间息屏休眠
    bool pauseOnFocusLost = false;    // 引擎主循环策略标志：失焦时是否降频/暂停音频与渲染
    bool preferDirectDisplay = false; // Linux 环境下是否尝试绕过合成器直出 DRM/KMS
};

class PlatformPowerAndPresent {
public:
    virtual ~PlatformPowerAndPresent() = default;

    [[nodiscard]] virtual Result ApplyPowerPolicy(const PowerAndDisplayPolicy& policy) = 0;

    // 查询当前是否处于绕过桌面合成器的直出呈现路径（Windows Independent Flip / Linux DRM-KMS）
    virtual bool IsDirectScanoutActive(const WindowHost& window) const = 0;

    virtual PowerAndDisplayPolicy GetActivePolicy() const = 0;

    // 全局电源抑制引用计数查询（供 T-08 / C-09 验证退出或析构后抑制计数必归零）
    static uint32_t GetGlobalInhibitCount() noexcept;
};

[[nodiscard]] Result CreatePlatformPowerAndPresent(
    std::unique_ptr<PlatformPowerAndPresent>& out);

}  // namespace rhi::platform
