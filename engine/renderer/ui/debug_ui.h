#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/renderer/passes/debug_hud_pass.h"

namespace renderer::ui {

struct UiInputState {
    float mouseX = 0.0f;         // 帧缓冲物理像素 X
    float mouseY = 0.0f;         // 帧缓冲物理像素 Y
    bool mouseDown = false;      // 左键当前处于按下状态
    bool mousePressed = false;   // 左键本帧刚按下（边沿触发）
    bool mouseReleased = false;  // 左键本帧刚松开（边沿触发）
    float wheelDeltaY = 0.0f;    // 垂直滚轮增量（>0 向上滚动）
    uint32_t fbWidth = 1280;
    uint32_t fbHeight = 720;
    float dtSeconds = 1.0f / 60.0f;
};

struct UiColor {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

// 零外部依赖即时模式 2D 调试 UI 上下文：
// 直接生成与 DebugHudPass 共享字体图集（128x64 5x7 ASCII + 槽位 96 实心块）的 HudVertex 顶点，
// 通过单次 DrawCall 叠加到最终画面，严格保持 renderer/ 零原生 API 泄漏（T-01）。
class DebugUiContext {
public:
    DebugUiContext() = default;

    // 帧生命周期：BeginFrame -> BeginPanel / 控件调用 / EndPanel -> EndFrame
    void BeginFrame(const UiInputState& input);
    void EndFrame();

    // 是否由 UI 接管鼠标/滚轮输入（防止拖动滑块或滚动面板时误触发 3D 相机旋转/缩放）
    bool WantsCaptureMouse() const noexcept { return wantsCaptureMouse_; }
    bool IsDraggingWidget() const noexcept { return activeId_ != 0; }

    // 底部中央操作反馈 Toast（例如保存预设、拖放重载资产成功/失败）
    void ShowToast(const std::string& message, float durationSeconds = 3.0f,
                   bool isError = false);

    // 可拖动、可折叠、可滚动面板
    // 返回 true 表示面板处于展开状态，调用方应绘制内部控件并成对调用 EndPanel()；
    // 返回 false 表示面板已收起至标题栏（此时仍需调用 EndPanel() 闭合面板状态）。
    bool BeginPanel(const char* id, const char* title, float defaultX, float defaultY,
                    float width, float maxHeight);
    void EndPanel();

    // 折叠分组标题（返回 true 表示该分组当前展开）
    bool Section(const char* id, const char* title, bool defaultOpen = true);

    // 基础交互控件
    void Label(const char* text, const UiColor& color = {0.78f, 0.88f, 0.96f, 1.0f});
    void Separator();
    bool Checkbox(const char* id, const char* label, bool* value);
    bool SliderFloat(const char* id, const char* label, float* value, float minVal, float maxVal,
                     const char* valueFmt = "%.2f");
    bool Button(const char* id, const char* label, bool highlighted = false);
    // 同行双按钮布局，返回 1 表示左按钮点击、2 表示右按钮点击、0 表示未点击
    int ButtonRow2(const char* idLeft, const char* labelLeft, bool highlightLeft,
                   const char* idRight, const char* labelRight, bool highlightRight);
    // 枚举/模式步进选择器：< valueLabel >，点击左箭头返回 -1，右箭头或主体返回 +1，否则返回 0
    int CycleSelector(const char* id, const char* label, const char* valueLabel);

    // 查询面板几何状态（便于自动化测试精确点击/拖拽验证）
    struct PanelBounds {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        bool collapsed = false;
        float scrollOffset = 0.0f;
    };
    bool GetPanelBounds(const char* id, PanelBounds& outBounds) const;
    void SetPanelCollapsed(const char* id, bool collapsed);
    void SetSectionOpen(const char* id, bool open);

    // 获取本帧生成的 HudVertex 列表（供 SceneRenderer::SetCustomOverlayVertices 提交）
    const std::vector<passes::HudVertex>& GetVertices() const noexcept { return vertices_; }

private:
    struct PanelState {
        float x = 12.0f;
        float y = 180.0f;
        float width = 320.0f;
        float height = 480.0f;
        float scrollY = 0.0f;
        float lastContentHeight = 0.0f;
        bool initialized = false;
        bool collapsed = false;
        bool dragging = false;
        float dragOffsetX = 0.0f;
        float dragOffsetY = 0.0f;
    };

    static uint64_t HashId(const char* str, uint64_t seed = 14695981039346656037ull) noexcept;
    bool PointInRect(float px, float py, float x, float y, float w, float h) const noexcept;
    bool IsRowVisible(float rowY, float rowH) const noexcept;

    void PushQuad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                  const UiColor& c);
    void PushRect(float x, float y, float w, float h, const UiColor& c);
    void PushOutline(float x, float y, float w, float h, float thickness, const UiColor& c);
    float PushText(float x, float y, float scale, const char* text, const UiColor& c,
                   float maxWidth = 1e6f);

    UiInputState input_{};
    float scale_ = 1.5f;
    bool wantsCaptureMouse_ = false;

    uint64_t hotId_ = 0;
    uint64_t activeId_ = 0;

    std::unordered_map<uint64_t, PanelState> panels_;
    std::unordered_map<uint64_t, bool> sections_;

    // 当前打开面板的布局游标
    bool inPanel_ = false;
    bool panelExpanded_ = false;
    uint64_t currentPanelId_ = 0;
    float panelX_ = 0.0f;
    float panelY_ = 0.0f;
    float panelW_ = 0.0f;
    float panelH_ = 0.0f;
    float contentTop_ = 0.0f;
    float contentBottom_ = 0.0f;
    float cursorY_ = 0.0f;
    float contentStartY_ = 0.0f;

    // Toast 状态
    std::string toastMessage_;
    float toastRemainingSec_ = 0.0f;
    bool toastIsError_ = false;

    std::vector<passes::HudVertex> vertices_;
};

}  // namespace renderer::ui
