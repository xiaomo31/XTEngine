#include "engine/renderer/ui/debug_ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace renderer::ui {
namespace {

constexpr uint32_t kAtlasWidth = 128;
constexpr uint32_t kAtlasHeight = 64;
constexpr uint32_t kCellSize = 8;
constexpr uint32_t kAtlasCols = kAtlasWidth / kCellSize;  // 16
constexpr uint32_t kMaxUiVertices = 49152;

constexpr UiColor kPanelBg{0.05f, 0.075f, 0.115f, 0.88f};
constexpr UiColor kPanelBorder{0.22f, 0.36f, 0.52f, 0.90f};
constexpr UiColor kHeaderBg{0.09f, 0.15f, 0.24f, 0.95f};
constexpr UiColor kHeaderAccent{0.20f, 0.82f, 0.94f, 0.96f};
constexpr UiColor kSectionBg{0.10f, 0.14f, 0.21f, 0.92f};
constexpr UiColor kSectionHover{0.14f, 0.20f, 0.30f, 0.95f};
constexpr UiColor kWidgetBg{0.10f, 0.13f, 0.19f, 0.92f};
constexpr UiColor kWidgetHover{0.16f, 0.22f, 0.31f, 0.96f};
constexpr UiColor kWidgetActive{0.20f, 0.29f, 0.42f, 0.98f};
constexpr UiColor kAccentCyan{0.22f, 0.84f, 0.95f, 0.95f};
constexpr UiColor kAccentGreen{0.24f, 0.86f, 0.56f, 0.95f};
constexpr UiColor kAccentAmber{0.98f, 0.74f, 0.26f, 0.96f};
constexpr UiColor kTextMain{0.92f, 0.96f, 1.00f, 1.00f};
constexpr UiColor kTextMuted{0.64f, 0.74f, 0.84f, 1.00f};

}  // namespace

uint64_t DebugUiContext::HashId(const char* str, uint64_t seed) noexcept {
    uint64_t h = seed;
    if (!str) return h;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(str); *p != '\0'; ++p) {
        h ^= static_cast<uint64_t>(*p);
        h *= 1099511628211ull;
    }
    return h == 0 ? 1ull : h;
}

bool DebugUiContext::PointInRect(float px, float py, float x, float y, float w,
                                 float h) const noexcept {
    return px >= x && px <= (x + w) && py >= y && py <= (y + h);
}

bool DebugUiContext::IsRowVisible(float rowY, float rowH) const noexcept {
    return (rowY >= contentTop_ - 0.5f) && ((rowY + rowH) <= contentBottom_ + 0.5f);
}

void DebugUiContext::PushQuad(float x0, float y0, float x1, float y1, float u0, float v0,
                              float u1, float v1, const UiColor& c) {
    if (vertices_.size() + 6 > kMaxUiVertices) return;
    vertices_.push_back({x0, y0, u0, v0, c.r, c.g, c.b, c.a});
    vertices_.push_back({x1, y0, u1, v0, c.r, c.g, c.b, c.a});
    vertices_.push_back({x1, y1, u1, v1, c.r, c.g, c.b, c.a});
    vertices_.push_back({x0, y0, u0, v0, c.r, c.g, c.b, c.a});
    vertices_.push_back({x1, y1, u1, v1, c.r, c.g, c.b, c.a});
    vertices_.push_back({x0, y1, u0, v1, c.r, c.g, c.b, c.a});
}

void DebugUiContext::PushRect(float x, float y, float w, float h, const UiColor& c) {
    if (w <= 0.0f || h <= 0.0f) return;
    // 与 DebugHudPass 共享槽位 96 (col=0, row=6) 全白实心像素块
    constexpr float u0 = 2.0f / static_cast<float>(kAtlasWidth);
    constexpr float u1 = 6.0f / static_cast<float>(kAtlasWidth);
    constexpr float v0 = (6.0f * kCellSize + 2.0f) / static_cast<float>(kAtlasHeight);
    constexpr float v1 = (6.0f * kCellSize + 6.0f) / static_cast<float>(kAtlasHeight);
    PushQuad(x, y, x + w, y + h, u0, v0, u1, v1, c);
}

void DebugUiContext::PushOutline(float x, float y, float w, float h, float thickness,
                                 const UiColor& c) {
    PushRect(x, y, w, thickness, c);
    PushRect(x, y + h - thickness, w, thickness, c);
    PushRect(x, y, thickness, h, c);
    PushRect(x + w - thickness, y, thickness, h, c);
}

float DebugUiContext::PushText(float x, float y, float scale, const char* text, const UiColor& c,
                               float maxWidth) {
    if (!text) return x;
    float penX = x;
    const float glyphW = 5.0f * scale;
    const float glyphH = 7.0f * scale;
    const float advanceX = 6.0f * scale;

    for (uint32_t i = 0; text[i] != '\0'; ++i) {
        const uint8_t ch = static_cast<uint8_t>(text[i]);
        if ((ch & 0xC0u) == 0x80u) continue;
        if ((penX - x) + glyphW > maxWidth) break;

        uint32_t glyphIdx = 0;
        if (ch >= 0x20u && ch <= 0x7Eu) {
            glyphIdx = ch - 0x20u;
        } else if (ch >= 0x80u) {
            glyphIdx = 95u;
        } else {
            penX += advanceX;
            continue;
        }

        if (glyphIdx != 0) {
            const uint32_t col = glyphIdx % kAtlasCols;
            const uint32_t row = glyphIdx / kAtlasCols;
            const float px = static_cast<float>(col * kCellSize + 1);
            const float py = static_cast<float>(row * kCellSize + 1);
            const float u0 = px / static_cast<float>(kAtlasWidth);
            const float u1 = (px + 5.0f) / static_cast<float>(kAtlasWidth);
            const float v0 = py / static_cast<float>(kAtlasHeight);
            const float v1 = (py + 7.0f) / static_cast<float>(kAtlasHeight);
            PushQuad(penX, y, penX + glyphW, y + glyphH, u0, v0, u1, v1, c);
        }
        penX += advanceX;
    }
    return penX;
}

void DebugUiContext::BeginFrame(const UiInputState& input) {
    input_ = input;
    vertices_.clear();
    hotId_ = 0;
    wantsCaptureMouse_ = (activeId_ != 0);
    inPanel_ = false;
    panelExpanded_ = false;

    const float baseScale =
        std::clamp(static_cast<float>(std::min(input.fbWidth, input.fbHeight)) / 480.0f, 1.0f, 2.2f);
    scale_ = baseScale;

    if (toastRemainingSec_ > 0.0f) {
        toastRemainingSec_ = std::max(0.0f, toastRemainingSec_ - std::max(0.0f, input.dtSeconds));
    }
}

void DebugUiContext::EndFrame() {
    // 若存在操作反馈 Toast，则在屏幕底部居中绘制
    if (toastRemainingSec_ > 0.0f && !toastMessage_.empty() && input_.fbWidth >= 320 &&
        input_.fbHeight >= 160) {
        const float alpha = std::clamp(toastRemainingSec_ / 0.45f, 0.0f, 1.0f);
        const float ts = scale_ * 1.05f;
        const float textW = static_cast<float>(toastMessage_.size()) * 6.0f * ts;
        const float boxW = std::min(static_cast<float>(input_.fbWidth) - 24.0f, textW + 18.0f * ts);
        const float boxH = 15.0f * ts;
        const float bx = 0.5f * (static_cast<float>(input_.fbWidth) - boxW);
        const float by = static_cast<float>(input_.fbHeight) - boxH - 14.0f;

        UiColor bg = toastIsError_ ? UiColor{0.26f, 0.07f, 0.08f, 0.90f * alpha}
                                   : UiColor{0.06f, 0.16f, 0.14f, 0.90f * alpha};
        UiColor accent = toastIsError_ ? UiColor{0.96f, 0.34f, 0.30f, 0.96f * alpha}
                                       : UiColor{0.24f, 0.90f, 0.62f, 0.96f * alpha};
        PushRect(bx, by, boxW, boxH, bg);
        PushRect(bx, by, 3.0f * ts, boxH, accent);
        PushOutline(bx, by, boxW, boxH, 1.0f, {accent.r, accent.g, accent.b, 0.65f * alpha});
        PushText(bx + 8.0f * ts, by + 4.0f * ts, ts, toastMessage_.c_str(),
                 {0.96f, 0.98f, 1.0f, alpha}, boxW - 14.0f * ts);
    }

    if (input_.mouseReleased || !input_.mouseDown) {
        activeId_ = 0;
        for (auto& kv : panels_) {
            kv.second.dragging = false;
        }
    }
}

void DebugUiContext::ShowToast(const std::string& message, float durationSeconds, bool isError) {
    toastMessage_ = message;
    toastRemainingSec_ = std::max(0.5f, durationSeconds);
    toastIsError_ = isError;
}

bool DebugUiContext::BeginPanel(const char* id, const char* title, float defaultX, float defaultY,
                                float width, float maxHeight) {
    const uint64_t pid = HashId(id);
    auto& ps = panels_[pid];
    if (!ps.initialized) {
        ps.x = defaultX;
        ps.y = defaultY;
        ps.initialized = true;
    }

    const float headerH = 16.0f * scale_;
    const float clampedW = std::min(width, std::max(140.0f, static_cast<float>(input_.fbWidth) - 16.0f));
    const float clampedMaxH =
        std::min(maxHeight, std::max(headerH + 40.0f, static_cast<float>(input_.fbHeight) - 16.0f));
    ps.width = clampedW;
    ps.height = ps.collapsed ? headerH : clampedMaxH;

    // 约束面板位置不飞出窗口
    ps.x = std::clamp(ps.x, 4.0f, std::max(4.0f, static_cast<float>(input_.fbWidth) - ps.width - 4.0f));
    ps.y = std::clamp(ps.y, 4.0f, std::max(4.0f, static_cast<float>(input_.fbHeight) - headerH - 4.0f));

    // 标题栏折叠按钮与拖拽移动
    const float collapseBtnW = 18.0f * scale_;
    const float collapseBtnX = ps.x + ps.width - collapseBtnW - 2.0f * scale_;
    const bool overCollapse =
        PointInRect(input_.mouseX, input_.mouseY, collapseBtnX, ps.y, collapseBtnW, headerH);
    const bool overHeader =
        PointInRect(input_.mouseX, input_.mouseY, ps.x, ps.y, ps.width, headerH);
    const bool overPanel =
        PointInRect(input_.mouseX, input_.mouseY, ps.x, ps.y, ps.width, ps.height);

    if (overPanel) {
        wantsCaptureMouse_ = true;
    }

    const uint64_t dragId = HashId("#drag", pid);
    if (overCollapse && input_.mousePressed && activeId_ == 0) {
        ps.collapsed = !ps.collapsed;
        ps.height = ps.collapsed ? headerH : clampedMaxH;
        wantsCaptureMouse_ = true;
    } else if (overHeader && input_.mousePressed && activeId_ == 0) {
        activeId_ = dragId;
        ps.dragging = true;
        ps.dragOffsetX = input_.mouseX - ps.x;
        ps.dragOffsetY = input_.mouseY - ps.y;
        wantsCaptureMouse_ = true;
    }

    if (ps.dragging && activeId_ == dragId && input_.mouseDown) {
        ps.x = std::clamp(input_.mouseX - ps.dragOffsetX, 4.0f,
                          std::max(4.0f, static_cast<float>(input_.fbWidth) - ps.width - 4.0f));
        ps.y = std::clamp(input_.mouseY - ps.dragOffsetY, 4.0f,
                          std::max(4.0f, static_cast<float>(input_.fbHeight) - headerH - 4.0f));
        wantsCaptureMouse_ = true;
    }

    // 处理面板滚轮滚动
    const float bodyH = std::max(0.0f, clampedMaxH - headerH - 4.0f * scale_);
    const float maxScroll = std::max(0.0f, ps.lastContentHeight - bodyH);
    if (!ps.collapsed && overPanel && std::abs(input_.wheelDeltaY) > 1e-4f) {
        ps.scrollY = std::clamp(ps.scrollY - input_.wheelDeltaY * 26.0f * scale_, 0.0f, maxScroll);
    } else {
        ps.scrollY = std::clamp(ps.scrollY, 0.0f, maxScroll);
    }

    // 绘制背景与标题栏
    if (!ps.collapsed) {
        PushRect(ps.x, ps.y, ps.width, ps.height, kPanelBg);
        PushOutline(ps.x, ps.y, ps.width, ps.height, 1.0f, kPanelBorder);
    }
    PushRect(ps.x, ps.y, ps.width, headerH, overHeader ? kSectionHover : kHeaderBg);
    PushRect(ps.x, ps.y, ps.width, 2.0f * scale_, kHeaderAccent);
    PushText(ps.x + 5.0f * scale_, ps.y + 4.5f * scale_, scale_, title ? title : "INSPECTOR",
             kTextMain, ps.width - collapseBtnW - 10.0f * scale_);

    // 折叠/展开按钮 [ - ] / [ + ]
    PushRect(collapseBtnX, ps.y + 3.0f * scale_, collapseBtnW - 2.0f * scale_,
             headerH - 5.0f * scale_, overCollapse ? kWidgetActive : kWidgetBg);
    PushText(collapseBtnX + 5.0f * scale_, ps.y + 4.5f * scale_, scale_,
             ps.collapsed ? "+" : "-", kAccentCyan);

    inPanel_ = true;
    panelExpanded_ = !ps.collapsed;
    currentPanelId_ = pid;
    panelX_ = ps.x;
    panelY_ = ps.y;
    panelW_ = ps.width;
    panelH_ = ps.height;
    contentTop_ = ps.y + headerH + 3.0f * scale_;
    contentBottom_ = ps.y + ps.height - 3.0f * scale_;
    contentStartY_ = contentTop_ - ps.scrollY;
    cursorY_ = contentStartY_;

    return panelExpanded_;
}

void DebugUiContext::EndPanel() {
    if (!inPanel_) return;
    auto& ps = panels_[currentPanelId_];
    if (panelExpanded_) {
        ps.lastContentHeight = std::max(0.0f, cursorY_ - contentStartY_);
        const float viewH = std::max(1.0f, contentBottom_ - contentTop_);
        if (ps.lastContentHeight > viewH + 1.0f) {
            // 绘制右侧紧凑滚动条并支持拖拽
            const float sbW = 4.5f * scale_;
            const float sbX = panelX_ + panelW_ - sbW - 2.0f * scale_;
            const float maxScroll = ps.lastContentHeight - viewH;
            const float fracVisible = std::clamp(viewH / ps.lastContentHeight, 0.12f, 1.0f);
            const float thumbH = std::max(16.0f * scale_, viewH * fracVisible);
            const float travel = std::max(1.0f, viewH - thumbH);
            const float thumbY = contentTop_ + travel * (ps.scrollY / std::max(1.0f, maxScroll));

            const uint64_t sbId = HashId("#scrollbar", currentPanelId_);
            const bool overSb =
                PointInRect(input_.mouseX, input_.mouseY, sbX - 3.0f, contentTop_, sbW + 6.0f, viewH);
            if (overSb) hotId_ = sbId;
            if (overSb && input_.mousePressed && activeId_ == 0) {
                activeId_ = sbId;
            }
            if (activeId_ == sbId && input_.mouseDown) {
                const float norm = std::clamp(
                    (input_.mouseY - contentTop_ - 0.5f * thumbH) / travel, 0.0f, 1.0f);
                ps.scrollY = norm * maxScroll;
                wantsCaptureMouse_ = true;
            }

            PushRect(sbX, contentTop_, sbW, viewH, {0.04f, 0.06f, 0.10f, 0.70f});
            PushRect(sbX, thumbY, sbW, thumbH,
                     (activeId_ == sbId || overSb) ? kAccentCyan : UiColor{0.34f, 0.48f, 0.64f, 0.85f});
        }
    }
    inPanel_ = false;
    panelExpanded_ = false;
}

bool DebugUiContext::Section(const char* id, const char* title, bool defaultOpen) {
    if (!inPanel_ || !panelExpanded_) return false;
    const uint64_t sid = HashId(id, currentPanelId_);
    auto it = sections_.find(sid);
    if (it == sections_.end()) {
        it = sections_.emplace(sid, defaultOpen).first;
    }

    const float padX = 5.0f * scale_;
    const float rowH = 13.0f * scale_;
    const float x = panelX_ + padX;
    const float w = panelW_ - padX * 2.0f - 7.0f * scale_;
    const float y = cursorY_;
    cursorY_ += rowH + 2.5f * scale_;

    if (IsRowVisible(y, rowH)) {
        const bool hovered = PointInRect(input_.mouseX, input_.mouseY, x, y, w, rowH);
        if (hovered) hotId_ = sid;
        if (hovered && input_.mousePressed && activeId_ == 0) {
            it->second = !it->second;
            wantsCaptureMouse_ = true;
        }
        PushRect(x, y, w, rowH, hovered ? kSectionHover : kSectionBg);
        PushRect(x, y, 2.5f * scale_, rowH, it->second ? kAccentCyan : kTextMuted);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%s %s", it->second ? "v" : ">", title ? title : "");
        PushText(x + 5.0f * scale_, y + 3.0f * scale_, scale_, buf,
                 it->second ? kAccentAmber : kTextMuted, w - 8.0f * scale_);
    }
    return it->second;
}

void DebugUiContext::Label(const char* text, const UiColor& color) {
    if (!inPanel_ || !panelExpanded_) return;
    const float padX = 7.0f * scale_;
    const float rowH = 10.0f * scale_;
    const float y = cursorY_;
    cursorY_ += rowH + 1.5f * scale_;

    if (IsRowVisible(y, rowH)) {
        PushText(panelX_ + padX, y + 1.5f * scale_, scale_, text ? text : "", color,
                 panelW_ - padX * 2.0f - 7.0f * scale_);
    }
}

void DebugUiContext::Separator() {
    if (!inPanel_ || !panelExpanded_) return;
    const float padX = 6.0f * scale_;
    const float y = cursorY_ + 2.0f * scale_;
    cursorY_ += 5.0f * scale_;
    if (IsRowVisible(y, 2.0f)) {
        PushRect(panelX_ + padX, y, panelW_ - padX * 2.0f - 7.0f * scale_, 1.0f,
                 {0.22f, 0.32f, 0.44f, 0.65f});
    }
}

bool DebugUiContext::Checkbox(const char* id, const char* label, bool* value) {
    if (!inPanel_ || !panelExpanded_ || !value) return false;
    const uint64_t wid = HashId(id, currentPanelId_);
    const float padX = 7.0f * scale_;
    const float rowH = 13.0f * scale_;
    const float x = panelX_ + padX;
    const float w = panelW_ - padX * 2.0f - 7.0f * scale_;
    const float y = cursorY_;
    cursorY_ += rowH + 2.0f * scale_;

    bool changed = false;
    if (IsRowVisible(y, rowH)) {
        const bool hovered = PointInRect(input_.mouseX, input_.mouseY, x, y, w, rowH);
        if (hovered) hotId_ = wid;
        if (hovered && input_.mousePressed && activeId_ == 0) {
            *value = !(*value);
            changed = true;
            wantsCaptureMouse_ = true;
        }
        PushRect(x, y, w, rowH, hovered ? kWidgetHover : kWidgetBg);

        const float pillW = 24.0f * scale_;
        const float pillH = 9.0f * scale_;
        const float pillX = x + w - pillW - 3.0f * scale_;
        const float pillY = y + 2.0f * scale_;
        PushRect(pillX, pillY, pillW, pillH,
                 *value ? UiColor{0.12f, 0.42f, 0.28f, 0.95f} : UiColor{0.16f, 0.18f, 0.24f, 0.95f});
        PushText(pillX + (*value ? 6.0f : 3.0f) * scale_, pillY + 1.0f * scale_, scale_,
                 *value ? "ON" : "OFF", *value ? kAccentGreen : kTextMuted);

        PushText(x + 4.0f * scale_, y + 3.0f * scale_, scale_, label ? label : "",
                 *value ? kTextMain : kTextMuted, pillX - x - 6.0f * scale_);
    }
    return changed;
}

bool DebugUiContext::SliderFloat(const char* id, const char* label, float* value, float minVal,
                                 float maxVal, const char* valueFmt) {
    if (!inPanel_ || !panelExpanded_ || !value || maxVal <= minVal) return false;
    const uint64_t wid = HashId(id, currentPanelId_);
    const float padX = 7.0f * scale_;
    const float rowH = 19.5f * scale_;
    const float x = panelX_ + padX;
    const float w = panelW_ - padX * 2.0f - 7.0f * scale_;
    const float y = cursorY_;
    cursorY_ += rowH + 2.5f * scale_;

    bool changed = false;
    const bool visible = IsRowVisible(y, rowH);
    const float trackX = x + 3.0f * scale_;
    const float trackY = y + 10.5f * scale_;
    const float trackW = std::max(20.0f, w - 6.0f * scale_);
    const float trackH = 6.5f * scale_;

    if (visible) {
        const bool hovered = PointInRect(input_.mouseX, input_.mouseY, x, y, w, rowH);
        if (hovered) hotId_ = wid;
        if (hovered && input_.mousePressed && activeId_ == 0) {
            activeId_ = wid;
            wantsCaptureMouse_ = true;
        }
    }

    if (activeId_ == wid && input_.mouseDown) {
        const float t = std::clamp((input_.mouseX - trackX) / trackW, 0.0f, 1.0f);
        const float nextVal = minVal + t * (maxVal - minVal);
        if (std::abs(nextVal - *value) > 1e-6f) {
            *value = nextVal;
            changed = true;
        }
        wantsCaptureMouse_ = true;
    }

    if (visible) {
        const bool active = (activeId_ == wid);
        const bool hovered = (hotId_ == wid);
        PushRect(x, y, w, rowH, active ? kWidgetActive : (hovered ? kWidgetHover : kWidgetBg));

        char valBuf[32];
        std::snprintf(valBuf, sizeof(valBuf), valueFmt ? valueFmt : "%.2f", *value);
        const float valW = static_cast<float>(std::strlen(valBuf)) * 6.0f * scale_;
        PushText(x + 4.0f * scale_, y + 2.0f * scale_, scale_, label ? label : "", kTextMain,
                 w - valW - 10.0f * scale_);
        PushText(x + w - valW - 3.0f * scale_, y + 2.0f * scale_, scale_, valBuf,
                 active ? kAccentAmber : kAccentCyan);

        const float frac = std::clamp((*value - minVal) / (maxVal - minVal), 0.0f, 1.0f);
        PushRect(trackX, trackY, trackW, trackH, {0.04f, 0.06f, 0.10f, 0.95f});
        PushRect(trackX, trackY, trackW * frac, trackH,
                 active ? kAccentAmber : UiColor{0.18f, 0.68f, 0.84f, 0.92f});
        const float knobW = 4.0f * scale_;
        const float knobX = std::clamp(trackX + trackW * frac - 0.5f * knobW, trackX,
                                       trackX + trackW - knobW);
        PushRect(knobX, trackY - 1.0f * scale_, knobW, trackH + 2.0f * scale_,
                 active ? UiColor{1.0f, 0.94f, 0.72f, 1.0f} : kTextMain);
    }
    return changed;
}

bool DebugUiContext::Button(const char* id, const char* label, bool highlighted) {
    if (!inPanel_ || !panelExpanded_) return false;
    const uint64_t wid = HashId(id, currentPanelId_);
    const float padX = 7.0f * scale_;
    const float rowH = 14.0f * scale_;
    const float x = panelX_ + padX;
    const float w = panelW_ - padX * 2.0f - 7.0f * scale_;
    const float y = cursorY_;
    cursorY_ += rowH + 2.5f * scale_;

    bool clicked = false;
    if (IsRowVisible(y, rowH)) {
        const bool hovered = PointInRect(input_.mouseX, input_.mouseY, x, y, w, rowH);
        if (hovered) hotId_ = wid;
        if (hovered && input_.mousePressed && activeId_ == 0) {
            clicked = true;
            wantsCaptureMouse_ = true;
        }
        UiColor bg = highlighted ? UiColor{0.14f, 0.36f, 0.46f, 0.95f} : kWidgetBg;
        if (hovered) bg = highlighted ? UiColor{0.20f, 0.48f, 0.60f, 0.98f} : kWidgetHover;
        PushRect(x, y, w, rowH, bg);
        PushOutline(x, y, w, rowH, 1.0f, highlighted ? kAccentCyan : kPanelBorder);
        const float textW =
            label ? static_cast<float>(std::strlen(label)) * 6.0f * scale_ : 0.0f;
        const float tx = x + std::max(4.0f * scale_, 0.5f * (w - textW));
        PushText(tx, y + 3.5f * scale_, scale_, label ? label : "", kTextMain, w - 8.0f * scale_);
    }
    return clicked;
}

int DebugUiContext::ButtonRow2(const char* idLeft, const char* labelLeft, bool highlightLeft,
                               const char* idRight, const char* labelRight, bool highlightRight) {
    if (!inPanel_ || !panelExpanded_) return 0;
    const float padX = 7.0f * scale_;
    const float rowH = 14.0f * scale_;
    const float gap = 4.0f * scale_;
    const float totalW = panelW_ - padX * 2.0f - 7.0f * scale_;
    const float halfW = 0.5f * (totalW - gap);
    const float x0 = panelX_ + padX;
    const float x1 = x0 + halfW + gap;
    const float y = cursorY_;
    cursorY_ += rowH + 2.5f * scale_;

    int result = 0;
    if (IsRowVisible(y, rowH)) {
        auto drawBtn = [&](const char* bid, const char* lbl, bool hi, float bx, int code) {
            const uint64_t wid = HashId(bid, currentPanelId_);
            const bool hovered = PointInRect(input_.mouseX, input_.mouseY, bx, y, halfW, rowH);
            if (hovered) hotId_ = wid;
            if (hovered && input_.mousePressed && activeId_ == 0) {
                result = code;
                wantsCaptureMouse_ = true;
            }
            UiColor bg = hi ? UiColor{0.14f, 0.36f, 0.46f, 0.95f} : kWidgetBg;
            if (hovered) bg = hi ? UiColor{0.20f, 0.48f, 0.60f, 0.98f} : kWidgetHover;
            PushRect(bx, y, halfW, rowH, bg);
            PushOutline(bx, y, halfW, rowH, 1.0f, hi ? kAccentCyan : kPanelBorder);
            const float tw = lbl ? static_cast<float>(std::strlen(lbl)) * 6.0f * scale_ : 0.0f;
            const float tx = bx + std::max(3.0f * scale_, 0.5f * (halfW - tw));
            PushText(tx, y + 3.5f * scale_, scale_, lbl ? lbl : "", kTextMain,
                     halfW - 6.0f * scale_);
        };
        drawBtn(idLeft, labelLeft, highlightLeft, x0, 1);
        drawBtn(idRight, labelRight, highlightRight, x1, 2);
    }
    return result;
}

int DebugUiContext::CycleSelector(const char* id, const char* label, const char* valueLabel) {
    if (!inPanel_ || !panelExpanded_) return 0;
    const uint64_t wid = HashId(id, currentPanelId_);
    const float padX = 7.0f * scale_;
    const float rowH = 14.0f * scale_;
    const float x = panelX_ + padX;
    const float w = panelW_ - padX * 2.0f - 7.0f * scale_;
    const float y = cursorY_;
    cursorY_ += rowH + 2.5f * scale_;

    int delta = 0;
    if (IsRowVisible(y, rowH)) {
        const float ctrlW = std::min(w * 0.56f, 112.0f * scale_);
        const float ctrlX = x + w - ctrlW;
        const float arrowW = 14.0f * scale_;
        const bool overLeft = PointInRect(input_.mouseX, input_.mouseY, ctrlX, y, arrowW, rowH);
        const bool overRight =
            PointInRect(input_.mouseX, input_.mouseY, ctrlX + ctrlW - arrowW, y, arrowW, rowH);
        const bool overMid = PointInRect(input_.mouseX, input_.mouseY, ctrlX + arrowW, y,
                                         ctrlW - 2.0f * arrowW, rowH);
        if (overLeft || overRight || overMid) hotId_ = wid;
        if (input_.mousePressed && activeId_ == 0) {
            if (overLeft) {
                delta = -1;
                wantsCaptureMouse_ = true;
            } else if (overRight || overMid) {
                delta = 1;
                wantsCaptureMouse_ = true;
            }
        }

        PushRect(x, y, w, rowH, kWidgetBg);
        PushText(x + 4.0f * scale_, y + 3.5f * scale_, scale_, label ? label : "", kTextMain,
                 ctrlX - x - 5.0f * scale_);

        PushRect(ctrlX, y + 1.0f * scale_, arrowW, rowH - 2.0f * scale_,
                 overLeft ? kWidgetActive : kSectionBg);
        PushText(ctrlX + 4.5f * scale_, y + 3.5f * scale_, scale_, "<", kAccentCyan);

        PushRect(ctrlX + ctrlW - arrowW, y + 1.0f * scale_, arrowW, rowH - 2.0f * scale_,
                 overRight ? kWidgetActive : kSectionBg);
        PushText(ctrlX + ctrlW - arrowW + 4.5f * scale_, y + 3.5f * scale_, scale_, ">",
                 kAccentCyan);

        const float midW = ctrlW - 2.0f * arrowW;
        PushRect(ctrlX + arrowW, y + 1.0f * scale_, midW, rowH - 2.0f * scale_,
                 overMid ? kWidgetHover : UiColor{0.07f, 0.10f, 0.16f, 0.94f});
        const char* vl = valueLabel ? valueLabel : "";
        const float tw = static_cast<float>(std::strlen(vl)) * 6.0f * scale_;
        const float tx = ctrlX + arrowW + std::max(2.0f * scale_, 0.5f * (midW - tw));
        PushText(tx, y + 3.5f * scale_, scale_, vl, kAccentAmber, midW - 4.0f * scale_);
    }
    return delta;
}

bool DebugUiContext::GetPanelBounds(const char* id, PanelBounds& outBounds) const {
    const auto it = panels_.find(HashId(id));
    if (it == panels_.end() || !it->second.initialized) return false;
    outBounds.x = it->second.x;
    outBounds.y = it->second.y;
    outBounds.width = it->second.width;
    outBounds.height = it->second.height;
    outBounds.collapsed = it->second.collapsed;
    outBounds.scrollOffset = it->second.scrollY;
    return true;
}

void DebugUiContext::SetPanelCollapsed(const char* id, bool collapsed) {
    auto& ps = panels_[HashId(id)];
    ps.collapsed = collapsed;
}

void DebugUiContext::SetSectionOpen(const char* id, bool open) {
    // 若面板尚未开启，直接按传入 id（带或不带面板种子）同步设置
    if (inPanel_) {
        sections_[HashId(id, currentPanelId_)] = open;
    } else {
        sections_[HashId(id)] = open;
    }
}

}  // namespace renderer::ui
