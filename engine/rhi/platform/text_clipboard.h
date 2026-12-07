#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "engine/rhi/platform/input_system.h"
#include "engine/rhi/platform/window_host.h"

namespace rhi::platform {

struct TextRect {
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
};

struct ImeCompositionView {
    const char* preeditUtf8 = "";   // 当前未确认组合串
    uint32_t cursorByteOffset = 0;  // 组合串内光标字节偏移
    uint32_t selectionLength = 0;
};

class TextAndClipboardService {
public:
    virtual ~TextAndClipboardService() = default;

    // 绑定窗口与可选输入控制器，用于同步帧边界拖放清理及派发 TextInput/ImeComposition/FileDrop 事件
    virtual void AttachWindow(WindowHost& window, InputController* input = nullptr) = 0;

    // 剪贴板（UTF-8）
    [[nodiscard]] virtual Result GetClipboardText(std::string& outUtf8) const = 0;
    [[nodiscard]] virtual Result SetClipboardText(const char* utf8Text) = 0;

    // IME 输入法开关与候选框定位（自绘 UI 文本框聚焦时激活，默认关闭防止拦截游戏热键 C-08）
    virtual void BeginTextInput(WindowHost& window, const TextRect& candidateAnchor) = 0;
    virtual void UpdateTextInputRect(WindowHost& window, const TextRect& candidateAnchor) = 0;
    virtual void EndTextInput(WindowHost& window) = 0;
    virtual bool IsTextInputActive() const = 0;
    virtual TextRect GetCandidateAnchor() const = 0;
    virtual ImeCompositionView GetCurrentComposition() const = 0;
    virtual const std::string& GetLastCommittedText() const = 0;

    // 文件拖放结果查询（在下一帧 PollEvents() 时自动清空 T-07）
    virtual std::span<const std::string> GetDroppedFiles() const = 0;

    // 原生后端回调 / 测试事件注入辅助
    virtual bool SimulateImeComposition(WindowHost& window, const char* preeditUtf8,
                                        uint32_t cursorByteOffset, uint32_t selectionLength) = 0;
    virtual bool SimulateTextCommit(WindowHost& window, const char* committedUtf8) = 0;
    virtual void SimulateFileDrop(WindowHost& window,
                                  std::span<const std::string> utf8Paths) = 0;
};

[[nodiscard]] Result CreateTextAndClipboardService(
    std::unique_ptr<TextAndClipboardService>& out);

}  // namespace rhi::platform
