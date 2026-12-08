#include "engine/ui/flex_ui.h"

#include <algorithm>
#include <cmath>

namespace engine::ui {
namespace {

constexpr float kWhiteU0 = 2.0f / 128.0f;
constexpr float kWhiteU1 = 6.0f / 128.0f;
constexpr float kWhiteV0 = 50.0f / 64.0f;
constexpr float kWhiteV1 = 54.0f / 64.0f;

struct IntrinsicSize {
    float w = 0.0f;
    float h = 0.0f;
};

TextExtent EstimateText(const FlexNode& node, SdfFontAtlas* font) {
    if (node.text.empty()) return {0.0f, 0.0f};
    const float sz = std::max(8.0f, node.style.fontSize);
    if (font) {
        return font->MeasureText(node.text, sz);
    }
    // 无字体图集对象时的确定性字符估算（供纯布局单元测试）
    float w = 0.0f;
    size_t pos = 0;
    while (pos < node.text.size()) {
        const uint32_t cp = DecodeUtf8Next(node.text, pos);
        if (cp == 0u) continue;
        w += (cp >= 0x2E80u) ? (sz * 0.96f) : (sz * 0.56f);
    }
    return {w, sz};
}

IntrinsicSize MeasureIntrinsic(const FlexNode& node, SdfFontAtlas* font) {
    if (!node.visible) return {0.0f, 0.0f};
    const FlexStyle& st = node.style;
    const float padX = st.padLeft + st.padRight;
    const float padY = st.padTop + st.padBottom;

    float contentW = 0.0f;
    float contentH = 0.0f;

    if (!node.text.empty()) {
        const TextExtent te = EstimateText(node, font);
        contentW = std::max(contentW, te.width);
        contentH = std::max(contentH, te.height);
    }
    if (node.kind == UiWidgetKind::ProgressBar) {
        contentW = std::max(contentW, 80.0f);
        contentH = std::max(contentH, 10.0f);
    }

    size_t visCount = 0;
    float childMainSum = 0.0f;
    float childCrossMax = 0.0f;
    const bool isRow = (st.direction == FlexDirection::Row);
    for (const auto& ch : node.children) {
        if (!ch.visible) continue;
        const IntrinsicSize cs = MeasureIntrinsic(ch, font);
        const float outerW = cs.w + ch.style.marginLeft + ch.style.marginRight;
        const float outerH = cs.h + ch.style.marginTop + ch.style.marginBottom;
        if (isRow) {
            childMainSum += outerW;
            childCrossMax = std::max(childCrossMax, outerH);
        } else {
            childMainSum += outerH;
            childCrossMax = std::max(childCrossMax, outerW);
        }
        ++visCount;
    }
    if (visCount > 0) {
        const float gapSum = st.gap * static_cast<float>(visCount - 1u);
        if (isRow) {
            contentW = std::max(contentW, childMainSum + gapSum);
            contentH = std::max(contentH, childCrossMax);
        } else {
            contentW = std::max(contentW, childCrossMax);
            contentH = std::max(contentH, childMainSum + gapSum);
        }
    }

    float w = (st.width > 0.0f) ? st.width : (contentW + padX);
    float h = (st.height > 0.0f) ? st.height : (contentH + padY);
    w = std::max(w, st.minWidth);
    h = std::max(h, st.minHeight);
    return {w, h};
}

void LayoutNodeRecursive(FlexNode& node, const UiRect& assignedRect, SdfFontAtlas* font) {
    node.computedRect = assignedRect;
    if (!node.visible || node.children.empty()) return;

    const FlexStyle& st = node.style;
    const float innerX = assignedRect.x + st.padLeft;
    const float innerY = assignedRect.y + st.padTop;
    const float innerW = std::max(0.0f, assignedRect.w - st.padLeft - st.padRight);
    const float innerH = std::max(0.0f, assignedRect.h - st.padTop - st.padBottom);
    const bool isRow = (st.direction == FlexDirection::Row);

    std::vector<size_t> visIndices;
    visIndices.reserve(node.children.size());
    std::vector<IntrinsicSize> intrSizes;
    intrSizes.reserve(node.children.size());

    float baseMainSum = 0.0f;
    float totalGrow = 0.0f;
    for (size_t i = 0; i < node.children.size(); ++i) {
        const FlexNode& ch = node.children[i];
        if (!ch.visible) continue;
        const IntrinsicSize is = MeasureIntrinsic(ch, font);
        visIndices.push_back(i);
        intrSizes.push_back(is);
        if (isRow) {
            baseMainSum += is.w + ch.style.marginLeft + ch.style.marginRight;
        } else {
            baseMainSum += is.h + ch.style.marginTop + ch.style.marginBottom;
        }
        totalGrow += std::max(0.0f, ch.style.flexGrow);
    }

    if (visIndices.empty()) return;

    const float gapSum = st.gap * static_cast<float>(visIndices.size() - 1u);
    const float availMain = isRow ? innerW : innerH;
    const float freeMain = std::max(0.0f, availMain - baseMainSum - gapSum);

    float leadOffset = 0.0f;
    float extraGap = 0.0f;
    if (totalGrow <= 1e-6f && freeMain > 0.0f) {
        switch (st.justify) {
            case FlexJustify::Start: break;
            case FlexJustify::Center: leadOffset = 0.5f * freeMain; break;
            case FlexJustify::End: leadOffset = freeMain; break;
            case FlexJustify::SpaceBetween:
                if (visIndices.size() > 1u) {
                    extraGap = freeMain / static_cast<float>(visIndices.size() - 1u);
                }
                break;
            case FlexJustify::SpaceAround:
                extraGap = freeMain / static_cast<float>(visIndices.size());
                leadOffset = 0.5f * extraGap;
                break;
        }
    }

    float cursorMain = (isRow ? innerX : innerY) + leadOffset;
    const float availCross = isRow ? innerH : innerW;

    for (size_t k = 0; k < visIndices.size(); ++k) {
        FlexNode& ch = node.children[visIndices[k]];
        const FlexStyle& cst = ch.style;
        const IntrinsicSize& is = intrSizes[k];

        const float growShare =
            (totalGrow > 1e-6f) ? (freeMain * std::max(0.0f, cst.flexGrow) / totalGrow) : 0.0f;

        UiRect childRect{};
        if (isRow) {
            const float cw = std::max(cst.minWidth, is.w + growShare);
            const float crossMargins = cst.marginTop + cst.marginBottom;
            float chH = is.h;
            float cy = innerY + cst.marginTop;
            if (st.align == FlexAlign::Stretch && cst.height <= 0.0f) {
                chH = std::max(cst.minHeight, availCross - crossMargins);
            } else if (st.align == FlexAlign::Center) {
                cy = innerY + 0.5f * (availCross - chH);
            } else if (st.align == FlexAlign::End) {
                cy = innerY + availCross - chH - cst.marginBottom;
            }
            childRect = {cursorMain + cst.marginLeft, cy, cw, chH};
            cursorMain += cst.marginLeft + cw + cst.marginRight + st.gap + extraGap;
        } else {
            const float chH = std::max(cst.minHeight, is.h + growShare);
            const float crossMargins = cst.marginLeft + cst.marginRight;
            float cw = is.w;
            float cx = innerX + cst.marginLeft;
            if (st.align == FlexAlign::Stretch && cst.width <= 0.0f) {
                cw = std::max(cst.minWidth, availCross - crossMargins);
            } else if (st.align == FlexAlign::Center) {
                cx = innerX + 0.5f * (availCross - cw);
            } else if (st.align == FlexAlign::End) {
                cx = innerX + availCross - cw - cst.marginRight;
            }
            childRect = {cx, cursorMain + cst.marginTop, cw, chH};
            cursorMain += cst.marginTop + chH + cst.marginBottom + st.gap + extraGap;
        }

        LayoutNodeRecursive(ch, childRect, font);
    }
}

void EvaluateInteractionRecursive(FlexNode& node, const UiPointerState& pointer,
                                  std::vector<std::string>* outClickedIds,
                                  bool* outPointerCaptured) {
    node.hovered = false;
    node.pressed = false;
    node.clicked = false;
    if (!node.visible) return;

    const bool inside = node.computedRect.Contains(pointer.x, pointer.y);
    if (inside) {
        if (node.kind == UiWidgetKind::Button) {
            node.hovered = true;
            node.pressed = pointer.down;
            if (pointer.justPressed) {
                node.clicked = true;
                if (outClickedIds) outClickedIds->push_back(node.id);
            }
            if (outPointerCaptured) *outPointerCaptured = true;
        } else if (node.interactive) {
            node.hovered = true;
            if (outPointerCaptured) *outPointerCaptured = true;
        }
    }

    for (auto& ch : node.children) {
        EvaluateInteractionRecursive(ch, pointer, outClickedIds, outPointerCaptured);
    }
}

void EmitNodeRecursive(const FlexNode& node, SdfFontAtlas& font,
                       std::vector<renderer::passes::HudVertex>& outVerts) {
    if (!node.visible) return;
    const UiRect& r = node.computedRect;
    const FlexStyle& st = node.style;

    // 1. 背景色（按钮支持悬停/按下高亮状态）
    UiColor bg = st.background;
    if (node.kind == UiWidgetKind::Button) {
        if (node.pressed && st.activeBackground.a > 0.0f) {
            bg = st.activeBackground;
        } else if (node.hovered && st.hoverBackground.a > 0.0f) {
            bg = st.hoverBackground;
        }
    }
    if (bg.a > 0.001f && r.w > 0.0f && r.h > 0.0f) {
        UiCanvas::PushSolidRect(outVerts, r.x, r.y, r.w, r.h, bg);
    }

    // 2. 进度条填充前景
    if (node.kind == UiWidgetKind::ProgressBar && r.w > 0.0f && r.h > 0.0f) {
        const float p = std::clamp(node.progress, 0.0f, 1.0f);
        const float fillW = (r.w - st.padLeft - st.padRight) * p;
        const float fillH = std::max(1.0f, r.h - st.padTop - st.padBottom);
        if (fillW > 0.5f) {
            UiCanvas::PushSolidRect(outVerts, r.x + st.padLeft, r.y + st.padTop, fillW, fillH,
                                    node.fillColor);
        }
    }

    // 3. 边框四边
    if (st.borderWidth > 0.0f && st.borderColor.a > 0.001f && r.w > 0.0f && r.h > 0.0f) {
        const float bw = st.borderWidth;
        UiCanvas::PushSolidRect(outVerts, r.x, r.y, r.w, bw, st.borderColor);
        UiCanvas::PushSolidRect(outVerts, r.x, r.y + r.h - bw, r.w, bw, st.borderColor);
        UiCanvas::PushSolidRect(outVerts, r.x, r.y, bw, r.h, st.borderColor);
        UiCanvas::PushSolidRect(outVerts, r.x + r.w - bw, r.y, bw, r.h, st.borderColor);
    }

    // 4. UTF-8 中英混排 SDF 矢量文本（同一 HudVertex 列表单 DrawCall 合批）
    if (!node.text.empty() && st.fontSize > 0.0f && st.textColor.a > 0.001f) {
        const TextExtent te = font.MeasureText(node.text, st.fontSize);
        const float innerX = r.x + st.padLeft;
        const float innerY = r.y + st.padTop;
        const float innerW = std::max(0.0f, r.w - st.padLeft - st.padRight);
        const float innerH = std::max(0.0f, r.h - st.padTop - st.padBottom);

        float tx = innerX;
        if (st.centerText || node.kind == UiWidgetKind::Button) {
            tx = innerX + std::max(0.0f, 0.5f * (innerW - te.width));
        }
        const float ty = innerY + std::max(0.0f, 0.5f * (innerH - te.height));
        (void)font.EmitTextVertices(node.text, tx, ty, st.fontSize, st.textColor.r, st.textColor.g,
                                    st.textColor.b, st.textColor.a, outVerts);
    }

    for (const auto& ch : node.children) {
        EmitNodeRecursive(ch, font, outVerts);
    }
}

}  // namespace

void ComputeFlexLayout(FlexNode& root, float viewportW, float viewportH,
                       const SafeAreaInsets& safeArea, SdfFontAtlas* font) {
    if (!root.visible || viewportW <= 0.0f || viewportH <= 0.0f) {
        root.computedRect = {};
        return;
    }

    const float safeX = std::max(0.0f, safeArea.left);
    const float safeY = std::max(0.0f, safeArea.top);
    const float safeW = std::max(1.0f, viewportW - safeArea.left - safeArea.right);
    const float safeH = std::max(1.0f, viewportH - safeArea.top - safeArea.bottom);

    const FlexStyle& st = root.style;
    const IntrinsicSize intr = MeasureIntrinsic(root, font);
    float rw = intr.w;
    float rh = intr.h;
    if (st.anchor == FlexAnchor::FullScreen) {
        rw = std::max(0.0f, safeW - st.marginLeft - st.marginRight);
        rh = std::max(0.0f, safeH - st.marginTop - st.marginBottom);
    } else {
        rw = std::min(rw, std::max(0.0f, safeW - st.marginLeft - st.marginRight));
        rh = std::min(rh, std::max(0.0f, safeH - st.marginTop - st.marginBottom));
    }

    float rx = safeX + st.marginLeft;
    float ry = safeY + st.marginTop;
    switch (st.anchor) {
        case FlexAnchor::FullScreen:
        case FlexAnchor::TopLeft:
            break;
        case FlexAnchor::TopCenter:
            rx = safeX + 0.5f * (safeW - rw);
            break;
        case FlexAnchor::TopRight:
            rx = safeX + safeW - rw - st.marginRight;
            break;
        case FlexAnchor::CenterLeft:
            ry = safeY + 0.5f * (safeH - rh);
            break;
        case FlexAnchor::Center:
            rx = safeX + 0.5f * (safeW - rw);
            ry = safeY + 0.5f * (safeH - rh);
            break;
        case FlexAnchor::CenterRight:
            rx = safeX + safeW - rw - st.marginRight;
            ry = safeY + 0.5f * (safeH - rh);
            break;
        case FlexAnchor::BottomLeft:
            ry = safeY + safeH - rh - st.marginBottom;
            break;
        case FlexAnchor::BottomCenter:
            rx = safeX + 0.5f * (safeW - rw);
            ry = safeY + safeH - rh - st.marginBottom;
            break;
        case FlexAnchor::BottomRight:
            rx = safeX + safeW - rw - st.marginRight;
            ry = safeY + safeH - rh - st.marginBottom;
            break;
    }

    // 严格钳位在安全区内（防止异形屏刘海/底栏遮挡）
    rx = std::clamp(rx, safeX, std::max(safeX, safeX + safeW - rw));
    ry = std::clamp(ry, safeY, std::max(safeY, safeY + safeH - rh));

    LayoutNodeRecursive(root, {rx, ry, rw, rh}, font);
}

void UiCanvas::PushSolidRect(std::vector<renderer::passes::HudVertex>& outVerts, float x, float y,
                             float w, float h, const UiColor& c) {
    if (w <= 0.0f || h <= 0.0f || c.a <= 0.001f) return;
    const float x1 = x + w;
    const float y1 = y + h;
    outVerts.push_back({x, y, kWhiteU0, kWhiteV0, c.r, c.g, c.b, c.a});
    outVerts.push_back({x1, y, kWhiteU1, kWhiteV0, c.r, c.g, c.b, c.a});
    outVerts.push_back({x1, y1, kWhiteU1, kWhiteV1, c.r, c.g, c.b, c.a});
    outVerts.push_back({x, y, kWhiteU0, kWhiteV0, c.r, c.g, c.b, c.a});
    outVerts.push_back({x1, y1, kWhiteU1, kWhiteV1, c.r, c.g, c.b, c.a});
    outVerts.push_back({x, y1, kWhiteU0, kWhiteV1, c.r, c.g, c.b, c.a});
}

void UiCanvas::EvaluateAndEmit(FlexNode& root, SdfFontAtlas& font, float viewportW,
                               float viewportH, const SafeAreaInsets& safeArea,
                               const UiPointerState& pointer,
                               std::vector<renderer::passes::HudVertex>& outVerts,
                               std::vector<std::string>* outClickedIds,
                               bool* outPointerCaptured) {
    if (outPointerCaptured) *outPointerCaptured = false;
    ComputeFlexLayout(root, viewportW, viewportH, safeArea, &font);
    EvaluateInteractionRecursive(root, pointer, outClickedIds, outPointerCaptured);
    EmitNodeRecursive(root, font, outVerts);
}

FlexNode UiCanvas::MakePanel(std::string id, FlexDirection dir, const UiColor& bg, float padH,
                             float padV, float gap) {
    FlexNode n{};
    n.id = std::move(id);
    n.kind = UiWidgetKind::Container;
    n.style.direction = dir;
    n.style.background = bg;
    n.style.borderWidth = 1.0f;
    n.style.borderColor = {0.30f, 0.72f, 0.96f, 0.55f};
    n.style.SetPadding(padH, padV);
    n.style.gap = gap;
    return n;
}

FlexNode UiCanvas::MakeLabel(std::string id, std::string utf8Text, float fontSize,
                             const UiColor& color) {
    FlexNode n{};
    n.id = std::move(id);
    n.kind = UiWidgetKind::Label;
    n.text = std::move(utf8Text);
    n.style.fontSize = fontSize;
    n.style.textColor = color;
    return n;
}

FlexNode UiCanvas::MakeButton(std::string id, std::string utf8Label, float fontSize,
                              const UiColor& bg) {
    FlexNode n{};
    n.id = std::move(id);
    n.kind = UiWidgetKind::Button;
    n.interactive = true;
    n.text = std::move(utf8Label);
    n.style.fontSize = fontSize;
    n.style.background = bg;
    n.style.hoverBackground = {std::min(1.0f, bg.r + 0.10f), std::min(1.0f, bg.g + 0.14f),
                               std::min(1.0f, bg.b + 0.18f), std::min(1.0f, bg.a + 0.06f)};
    n.style.activeBackground = {std::min(1.0f, bg.r + 0.18f), std::min(1.0f, bg.g + 0.24f),
                                std::min(1.0f, bg.b + 0.28f), 1.0f};
    n.style.borderWidth = 1.0f;
    n.style.borderColor = {0.42f, 0.82f, 1.0f, 0.75f};
    n.style.textColor = {0.96f, 0.98f, 1.0f, 1.0f};
    n.style.centerText = true;
    n.style.SetPadding(12.0f, 6.0f);
    return n;
}

FlexNode UiCanvas::MakeProgressBar(std::string id, float progress, float height,
                                   const UiColor& fill) {
    FlexNode n{};
    n.id = std::move(id);
    n.kind = UiWidgetKind::ProgressBar;
    n.progress = std::clamp(progress, 0.0f, 1.0f);
    n.fillColor = fill;
    n.style.height = height;
    n.style.background = {0.08f, 0.12f, 0.18f, 0.85f};
    n.style.borderWidth = 1.0f;
    n.style.borderColor = {0.32f, 0.62f, 0.82f, 0.65f};
    n.style.SetPadding(2.0f);
    return n;
}

}  // namespace engine::ui
