#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/renderer/passes/debug_hud_pass.h"
#include "engine/ui/ttf_sdf_font.h"

namespace engine::ui {

struct SafeAreaInsets {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};

enum class FlexDirection : uint8_t {
    Row = 0,
    Column = 1,
};

enum class FlexJustify : uint8_t {
    Start = 0,
    Center = 1,
    End = 2,
    SpaceBetween = 3,
    SpaceAround = 4,
};

enum class FlexAlign : uint8_t {
    Start = 0,
    Center = 1,
    End = 2,
    Stretch = 3,
};

enum class FlexAnchor : uint8_t {
    TopLeft = 0,
    TopCenter = 1,
    TopRight = 2,
    CenterLeft = 3,
    Center = 4,
    CenterRight = 5,
    BottomLeft = 6,
    BottomCenter = 7,
    BottomRight = 8,
    FullScreen = 9,
};

enum class UiWidgetKind : uint8_t {
    Container = 0,
    Label = 1,
    Button = 2,
    ProgressBar = 3,
    Spacer = 4,
};

struct UiColor {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

struct UiRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool Contains(float px, float py) const noexcept {
        return w > 0.0f && h > 0.0f && px >= x && px <= x + w && py >= y && py <= y + h;
    }
};

struct FlexStyle {
    FlexDirection direction = FlexDirection::Column;
    FlexJustify justify = FlexJustify::Start;
    FlexAlign align = FlexAlign::Stretch;
    FlexAnchor anchor = FlexAnchor::TopLeft;

    float width = 0.0f;       // <= 0 表示自适应内容或随父级拉伸
    float height = 0.0f;
    float minWidth = 0.0f;
    float minHeight = 0.0f;
    float flexGrow = 0.0f;

    float padLeft = 0.0f;
    float padTop = 0.0f;
    float padRight = 0.0f;
    float padBottom = 0.0f;

    float marginLeft = 0.0f;
    float marginTop = 0.0f;
    float marginRight = 0.0f;
    float marginBottom = 0.0f;

    float gap = 0.0f;
    float borderWidth = 0.0f;

    UiColor background{0.0f, 0.0f, 0.0f, 0.0f};
    UiColor borderColor{0.0f, 0.0f, 0.0f, 0.0f};
    UiColor hoverBackground{0.0f, 0.0f, 0.0f, 0.0f};
    UiColor activeBackground{0.0f, 0.0f, 0.0f, 0.0f};
    UiColor textColor{0.94f, 0.97f, 1.0f, 1.0f};
    float fontSize = 18.0f;
    bool centerText = false;

    void SetPadding(float all) noexcept {
        padLeft = padTop = padRight = padBottom = all;
    }
    void SetPadding(float horiz, float vert) noexcept {
        padLeft = padRight = horiz;
        padTop = padBottom = vert;
    }
    void SetMargin(float all) noexcept {
        marginLeft = marginTop = marginRight = marginBottom = all;
    }
};

struct FlexNode {
    std::string id;
    UiWidgetKind kind = UiWidgetKind::Container;
    std::string text;
    float progress = 0.0f;
    UiColor fillColor{0.22f, 0.78f, 0.96f, 0.95f};
    FlexStyle style{};
    std::vector<FlexNode> children;

    bool visible = true;
    bool interactive = false;  // Button 自动开启交互；Container 设为 true 可拦截底层触控

    // 布局与交互求解输出
    UiRect computedRect{};
    bool hovered = false;
    bool pressed = false;
    bool clicked = false;

    FlexNode& AddChild(FlexNode child) {
        children.push_back(std::move(child));
        return children.back();
    }
};

struct UiPointerState {
    float x = -1e6f;
    float y = -1e6f;
    bool down = false;
    bool justPressed = false;
    bool justReleased = false;
};

// 弹性 Flex 布局求解器：结合视口尺寸、安全区 SafeAreaInsets、锚点与子项 flexGrow/justify/align 计算精确像素矩形
void ComputeFlexLayout(FlexNode& root, float viewportW, float viewportH,
                       const SafeAreaInsets& safeArea = {}, SdfFontAtlas* font = nullptr);

// 游戏 UI 画布：执行 Flex 布局求解、按钮点击命中检测，并将实心卡片/进度条/SDF 中英矢量文本合批至单个 HudVertex 数组
class UiCanvas {
public:
    static void PushSolidRect(std::vector<renderer::passes::HudVertex>& outVerts, float x, float y,
                              float w, float h, const UiColor& c);

    static void EvaluateAndEmit(FlexNode& root, SdfFontAtlas& font, float viewportW,
                                float viewportH, const SafeAreaInsets& safeArea,
                                const UiPointerState& pointer,
                                std::vector<renderer::passes::HudVertex>& outVerts,
                                std::vector<std::string>* outClickedIds = nullptr,
                                bool* outPointerCaptured = nullptr);

    // 便捷构建辅助函数
    static FlexNode MakePanel(std::string id, FlexDirection dir, const UiColor& bg,
                              float padH = 12.0f, float padV = 10.0f, float gap = 8.0f);
    static FlexNode MakeLabel(std::string id, std::string utf8Text, float fontSize = 18.0f,
                              const UiColor& color = {0.95f, 0.97f, 1.0f, 1.0f});
    static FlexNode MakeButton(std::string id, std::string utf8Label, float fontSize = 17.0f,
                               const UiColor& bg = {0.14f, 0.24f, 0.38f, 0.92f});
    static FlexNode MakeProgressBar(std::string id, float progress, float height = 10.0f,
                                    const UiColor& fill = {0.26f, 0.84f, 0.96f, 0.95f});
};

}  // namespace engine::ui
