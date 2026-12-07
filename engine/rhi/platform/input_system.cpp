#include "engine/rhi/platform/input_system.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <vector>

namespace rhi::platform {
namespace {

uint64_t NowMonotonicNs() noexcept {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

class InputControllerImpl final : public InputController {
public:
    InputControllerImpl() {
        frameEvents_.reserve(256);
        stagedEvents_.reserve(256);
    }

    ~InputControllerImpl() override {
        // 5.7 RAII 安全承诺：销毁前无条件解除指针锁定、释放原始鼠标并恢复系统光标可见性
        if (attachedWindow_) {
            pointerLocked_ = false;
            rawMouseActive_ = false;
            cursorVisible_ = true;
            attachedWindow_->RegisterInputCallbacks({});
            attachedWindow_->SetPointerLockState(false);
            attachedWindow_->SetRawMouseState(false);
        }
    }

    void AttachWindow(WindowHost& window) override {
        if (attachedWindow_ == &window) return;
        attachedWindow_ = &window;
        window.RegisterPollCallback([this]() {
            frameEvents_.clear();
            frameEvents_.swap(stagedEvents_);
        });
        window.RegisterFocusLostCallback([this]() {
            if (!attachedWindow_) return;
            const bool wasLocked = pointerLocked_;
            pointerLocked_ = false;
            cursorVisible_ = true;
            attachedWindow_->SetPointerLockState(false);
            if (wasLocked || true) {
                InputEvent ev{};
                ev.type = InputEventType::FocusLost;
                ev.timestampNs = AdvanceTimestamp(0);
                stagedEvents_.push_back(ev);
            }
        });
        WindowInputCallbacks cbs{};
        cbs.onKey = [this](uint32_t keyCode, uint32_t modifiers, bool pressed, bool isRepeat) {
            if (!attachedWindow_) return;
            InputEvent ev{};
            ev.type = pressed ? InputEventType::KeyDown : InputEventType::KeyUp;
            ev.keyCode = keyCode;
            ev.modifiers = modifiers;
            ev.isRepeat = isRepeat;
            InjectEvent(*attachedWindow_, ev);
        };
        cbs.onMouseButton = [this](uint32_t button, uint32_t modifiers, bool pressed, float x,
                                   float y) {
            if (!attachedWindow_) return;
            InputEvent ev{};
            ev.type = pressed ? InputEventType::MouseButtonDown : InputEventType::MouseButtonUp;
            ev.keyCode = button;
            ev.modifiers = modifiers;
            ev.x = x;
            ev.y = y;
            InjectEvent(*attachedWindow_, ev);
        };
        cbs.onCursorPos = [this](float x, float y) {
            if (!attachedWindow_ || pointerLocked_) return;
            cursorX_ = x;
            cursorY_ = y;
            InputEvent ev{};
            ev.type = InputEventType::MouseMove;
            ev.x = x;
            ev.y = y;
            InjectEvent(*attachedWindow_, ev);
        };
        cbs.onRawMouseDelta = [this](float rawDx, float rawDy) {
            if (!attachedWindow_ || !rawMouseActive_) return;
            InputEvent ev{};
            ev.type = InputEventType::MouseRawDelta;
            ev.x = rawDx;
            ev.y = rawDy;
            InjectEvent(*attachedWindow_, ev);
        };
        cbs.onMouseWheel = [this](float dx, float dy) {
            if (!attachedWindow_) return;
            InputEvent ev{};
            ev.type = InputEventType::MouseWheel;
            ev.x = dx;
            ev.y = dy;
            InjectEvent(*attachedWindow_, ev);
        };
        window.RegisterInputCallbacks(std::move(cbs));
    }

    Result SetRawMouseInput(WindowHost& window, bool enabled) override {
        AttachWindow(window);
        if (enabled && !rawMouseHardwareSupported_) {
            // C-05: 硬件/平台不支持原生 Raw Input 时必须显式返回 Unsupported，严禁静默伪造
            rawMouseActive_ = false;
            window.SetRawMouseState(false);
            return Result::Failure(ErrorCode::Unsupported,
                                   "Hardware Raw Mouse Input is not supported on this platform");
        }
        rawMouseActive_ = enabled;
        window.SetRawMouseState(enabled);
        return Result::Success();
    }

    Result SetPointerLock(WindowHost& window, bool locked) override {
        AttachWindow(window);
        if (locked && !window.GetStateFlags().focused) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "Cannot lock pointer while window is unfocused");
        }
        pointerLocked_ = locked;
        cursorVisible_ = !locked;
        window.SetPointerLockState(locked);
        return Result::Success();
    }

    bool IsRawMouseInputActive(const WindowHost& window) const override {
        if (attachedWindow_ == &window) return rawMouseActive_;
        return window.GetStateFlags().rawMouseActive;
    }

    bool IsPointerLocked(const WindowHost& window) const override {
        if (attachedWindow_ == &window) return pointerLocked_;
        return window.GetStateFlags().pointerLocked;
    }

    bool IsCursorVisible(const WindowHost& window) const override {
        if (attachedWindow_ == &window) return cursorVisible_;
        return !window.GetStateFlags().pointerLocked;
    }

    std::span<const InputEvent> GetEvents() const override { return frameEvents_; }

    void SetSystemHotkeyPassthrough(bool allowOsHotkeys) override {
        allowOsHotkeys_ = allowOsHotkeys;
    }

    bool IsSystemHotkeyPassthrough() const override { return allowOsHotkeys_; }

    void SetRawMouseHardwareSupported(bool supported) override {
        rawMouseHardwareSupported_ = supported;
        if (!supported && rawMouseActive_) {
            rawMouseActive_ = false;
            if (attachedWindow_) attachedWindow_->SetRawMouseState(false);
        }
    }

    void SetOsCursorAccelerationScale(float uiCursorScale) override {
        osCursorAccelScale_ = std::max(0.1f, uiCursorScale);
    }

    void InjectEvent(WindowHost& window, const InputEvent& event) override {
        AttachWindow(window);
        InputEvent stamped = event;
        stamped.timestampNs = AdvanceTimestamp(event.timestampNs);

        if (stamped.type == InputEventType::FocusLost) {
            // C-06: 收到失焦事件必须立即释放 PointerLock 并恢复光标可见性
            pointerLocked_ = false;
            cursorVisible_ = true;
            window.SetPointerLockState(false);
            stagedEvents_.push_back(stamped);
            return;
        }
        if (stamped.type == InputEventType::FocusGained) {
            stagedEvents_.push_back(stamped);
            return;
        }
        stagedEvents_.push_back(stamped);
    }

    void InjectRawMouseSample(WindowHost& window, float rawDx, float rawDy,
                              uint64_t timestampNs) override {
        AttachWindow(window);
        uint64_t ts = AdvanceTimestamp(timestampNs);

        // UI 绝对坐标路径受系统加速倍率影响（仅在非 PointerLock 时更新自由光标位置）
        if (!pointerLocked_) {
            cursorX_ += rawDx * osCursorAccelScale_;
            cursorY_ += rawDy * osCursorAccelScale_;
            InputEvent moveEv{};
            moveEv.type = InputEventType::MouseMove;
            moveEv.timestampNs = ts;
            moveEv.x = cursorX_;
            moveEv.y = cursorY_;
            stagedEvents_.push_back(moveEv);
        }

        // C-05: 原始鼠标相对位移严格保持硬件原始计数，绝不乘系统加速曲线
        if (rawMouseActive_) {
            InputEvent rawEv{};
            rawEv.type = InputEventType::MouseRawDelta;
            rawEv.timestampNs = ts;
            rawEv.x = rawDx;
            rawEv.y = rawDy;
            stagedEvents_.push_back(rawEv);
        }
    }

private:
    uint64_t AdvanceTimestamp(uint64_t candidateNs) noexcept {
        uint64_t ts = (candidateNs != 0) ? candidateNs : NowMonotonicNs();
        if (ts < lastTimestampNs_) {
            ts = lastTimestampNs_;
        }
        lastTimestampNs_ = ts;
        return ts;
    }

    WindowHost* attachedWindow_ = nullptr;
    bool rawMouseHardwareSupported_ = true;
    bool rawMouseActive_ = false;
    bool pointerLocked_ = false;
    bool cursorVisible_ = true;
    bool allowOsHotkeys_ = true;
    float osCursorAccelScale_ = 1.0f;
    float cursorX_ = 0.0f;
    float cursorY_ = 0.0f;
    uint64_t lastTimestampNs_ = 0;

    std::vector<InputEvent> stagedEvents_;
    std::vector<InputEvent> frameEvents_;
};

class GamepadSubsystemImpl final : public GamepadSubsystem {
public:
    void SetMuteWhenUnfocused(bool muteWhenUnfocused) override {
        muteWhenUnfocused_ = muteWhenUnfocused;
    }

    bool PollGamepad(uint32_t gamepadIndex, bool windowFocused,
                     GamepadState& outState) const override {
        outState = {};
        if (gamepadIndex >= kMaxGamepads) return false;
        const auto& pad = pads_[gamepadIndex];
        if (!pad.connected) return false;
        if (muteWhenUnfocused_ && !windowFocused) {
            outState.connected = true;
            outState.timestampNs = pad.timestampNs;
            return true;
        }
        outState = pad;
        return true;
    }

    void SimulateGamepadState(uint32_t gamepadIndex, const GamepadState& state) override {
        if (gamepadIndex >= kMaxGamepads) return;
        pads_[gamepadIndex] = state;
        if (pads_[gamepadIndex].timestampNs == 0) {
            pads_[gamepadIndex].timestampNs = NowMonotonicNs();
        }
    }

private:
    static constexpr uint32_t kMaxGamepads = 4;
    bool muteWhenUnfocused_ = true;
    std::array<GamepadState, kMaxGamepads> pads_{};
};

}  // namespace

Result CreateInputController(std::unique_ptr<InputController>& out) {
    out = std::make_unique<InputControllerImpl>();
    return Result::Success();
}

Result CreateGamepadSubsystem(std::unique_ptr<GamepadSubsystem>& out) {
    out = std::make_unique<GamepadSubsystemImpl>();
    return Result::Success();
}

}  // namespace rhi::platform
