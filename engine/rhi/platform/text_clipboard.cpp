#include "engine/rhi/platform/text_clipboard.h"

#include <algorithm>
#include <vector>

namespace rhi::platform {
namespace {

std::string NormalizeUtf8Path(const std::string& raw) {
    std::string out = raw;
    for (char& ch : out) {
        if (ch == '\\') ch = '/';
    }
    return out;
}

class TextAndClipboardServiceImpl final : public TextAndClipboardService {
public:
    void AttachWindow(WindowHost& window, InputController* input) override {
        if (input) attachedInput_ = input;
        if (attachedWindow_ == &window) return;
        attachedWindow_ = &window;
        window.RegisterPollCallback([this]() {
            // 4.3 / T-07: 上一帧已消费的拖放列表在新一帧 PollEvents() 时自动清空，并装入新到达拖放路径
            currentFrameDrops_.clear();
            currentFrameDrops_.swap(stagedDrops_);
        });
        window.RegisterFileDropCallback([this, &window](std::span<const std::string> paths) {
            SimulateFileDrop(window, paths);
        });
    }

    Result GetClipboardText(std::string& outUtf8) const override {
        outUtf8 = clipboardUtf8_;
        return Result::Success();
    }

    Result SetClipboardText(const char* utf8Text) override {
        if (!utf8Text) {
            return Result::Failure(ErrorCode::InvalidArgument, "SetClipboardText utf8Text is null");
        }
        clipboardUtf8_ = utf8Text;
        return Result::Success();
    }

    void BeginTextInput(WindowHost& window, const TextRect& candidateAnchor) override {
        AttachWindow(window, attachedInput_);
        textInputActive_ = true;
        candidateAnchor_ = candidateAnchor;
    }

    void UpdateTextInputRect(WindowHost& window, const TextRect& candidateAnchor) override {
        AttachWindow(window, attachedInput_);
        candidateAnchor_ = candidateAnchor;
    }

    void EndTextInput(WindowHost& window) override {
        AttachWindow(window, attachedInput_);
        textInputActive_ = false;
        preeditUtf8_.clear();
        cursorByteOffset_ = 0;
        selectionLength_ = 0;
    }

    bool IsTextInputActive() const override { return textInputActive_; }

    TextRect GetCandidateAnchor() const override { return candidateAnchor_; }

    ImeCompositionView GetCurrentComposition() const override {
        ImeCompositionView view{};
        view.preeditUtf8 = preeditUtf8_.c_str();
        view.cursorByteOffset = cursorByteOffset_;
        view.selectionLength = selectionLength_;
        return view;
    }

    const std::string& GetLastCommittedText() const override { return lastCommittedUtf8_; }

    std::span<const std::string> GetDroppedFiles() const override { return currentFrameDrops_; }

    bool SimulateImeComposition(WindowHost& window, const char* preeditUtf8,
                                uint32_t cursorByteOffset, uint32_t selectionLength) override {
        AttachWindow(window, attachedInput_);
        // C-08: 非 BeginTextInput 期间抑制系统 IME 组合态，杜绝中文输入法劫持游戏 WASD 热键
        if (!textInputActive_) {
            return false;
        }
        preeditUtf8_ = preeditUtf8 ? preeditUtf8 : "";
        cursorByteOffset_ =
            std::min<uint32_t>(cursorByteOffset, static_cast<uint32_t>(preeditUtf8_.size()));
        selectionLength_ = selectionLength;
        if (attachedInput_) {
            InputEvent ev{};
            ev.type = InputEventType::ImeComposition;
            attachedInput_->InjectEvent(window, ev);
        }
        return true;
    }

    bool SimulateTextCommit(WindowHost& window, const char* committedUtf8) override {
        AttachWindow(window, attachedInput_);
        if (!textInputActive_ || !committedUtf8) {
            return false;
        }
        lastCommittedUtf8_ = committedUtf8;
        preeditUtf8_.clear();
        cursorByteOffset_ = 0;
        selectionLength_ = 0;
        if (attachedInput_) {
            InputEvent ev{};
            ev.type = InputEventType::TextInput;
            attachedInput_->InjectEvent(window, ev);
        }
        return true;
    }

    void SimulateFileDrop(WindowHost& window, std::span<const std::string> utf8Paths) override {
        AttachWindow(window, attachedInput_);
        for (const auto& p : utf8Paths) {
            stagedDrops_.push_back(NormalizeUtf8Path(p));
        }
        if (attachedInput_ && !utf8Paths.empty()) {
            InputEvent ev{};
            ev.type = InputEventType::FileDrop;
            attachedInput_->InjectEvent(window, ev);
        }
    }

private:
    WindowHost* attachedWindow_ = nullptr;
    InputController* attachedInput_ = nullptr;
    std::string clipboardUtf8_;
    bool textInputActive_ = false;
    TextRect candidateAnchor_{};
    std::string preeditUtf8_;
    uint32_t cursorByteOffset_ = 0;
    uint32_t selectionLength_ = 0;
    std::string lastCommittedUtf8_;
    std::vector<std::string> stagedDrops_;
    std::vector<std::string> currentFrameDrops_;
};

}  // namespace

Result CreateTextAndClipboardService(std::unique_ptr<TextAndClipboardService>& out) {
    out = std::make_unique<TextAndClipboardServiceImpl>();
    return Result::Success();
}

}  // namespace rhi::platform
