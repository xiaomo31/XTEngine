#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "engine/rhi/platform/window_host.h"

namespace rhi::platform {

enum class InputEventType : uint32_t {
    KeyDown,
    KeyUp,
    MouseButtonDown,
    MouseButtonUp,
    MouseMove,       // 窗口内绝对坐标（用于自绘 UI 光标）
    MouseRawDelta,   // 原始鼠标相对位移（用于视角旋转，严格绕过系统加速曲线 C-05）
    MouseWheel,
    TouchBegin,
    TouchMove,
    TouchEnd,
    FocusGained,
    FocusLost,       // 触发失焦暂停与自动解锁指针（C-06）
    TextInput,       // Unicode UTF-8 最终字符提交
    ImeComposition,  // IME 组合字符串与光标/选区信息
    FileDrop,        // 拖放文件路径列表到达通知
};

enum InputModifier : uint32_t {
    InputMod_None  = 0,
    InputMod_Shift = 1u << 0,
    InputMod_Ctrl  = 1u << 1,
    InputMod_Alt   = 1u << 2,
    InputMod_Super = 1u << 3,
};

struct InputEvent {
    InputEventType type = InputEventType::MouseMove;
    uint64_t timestampNs = 0;  // 单调时钟纳秒戳（C-07 单调非降）
    uint32_t keyCode = 0;      // 物理扫描码/虚拟键码
    uint32_t modifiers = 0;    // Shift / Ctrl / Alt / Super
    float x = 0.0f;            // 绝对 X 或 Raw dx / Wheel dx
    float y = 0.0f;            // 绝对 Y 或 Raw dy / Wheel dy
    uint32_t pointerId = 0;    // 触摸点或设备 ID
    bool isRepeat = false;
};

class InputController {
public:
    virtual ~InputController() = default;

    // 绑定窗口宿主以同步帧事件推进与 FocusLost 自动解锁
    virtual void AttachWindow(WindowHost& window) = 0;

    // 原始鼠标与指针锁定（FPS 视角核心控制）
    [[nodiscard]] virtual Result SetRawMouseInput(WindowHost& window, bool enabled) = 0;
    [[nodiscard]] virtual Result SetPointerLock(WindowHost& window, bool locked) = 0;
    virtual bool IsRawMouseInputActive(const WindowHost& window) const = 0;
    virtual bool IsPointerLocked(const WindowHost& window) const = 0;
    virtual bool IsCursorVisible(const WindowHost& window) const = 0;

    // 读取本帧轮询到的带单调时间戳事件序列（至下次 PollEvents 前有效）
    virtual std::span<const InputEvent> GetEvents() const = 0;

    // 全局系统热键策略：默认允许 Alt+Tab / Win 键切出
    virtual void SetSystemHotkeyPassthrough(bool allowOsHotkeys) = 0;
    virtual bool IsSystemHotkeyPassthrough() const = 0;

    // 硬件支持模拟与事件注入（供原生后端与契约单测验证 C-05/C-06/C-07）
    virtual void SetRawMouseHardwareSupported(bool supported) = 0;
    virtual void SetOsCursorAccelerationScale(float uiCursorScale) = 0;
    virtual void InjectEvent(WindowHost& window, const InputEvent& event) = 0;
    virtual void InjectRawMouseSample(WindowHost& window, float rawDx, float rawDy,
                                      uint64_t timestampNs = 0) = 0;
};

// 独立于窗口句柄的游戏手柄子系统（Q-08）
struct GamepadState {
    bool connected = false;
    uint32_t buttonsMask = 0;
    float leftStickX = 0.0f;
    float leftStickY = 0.0f;
    float rightStickX = 0.0f;
    float rightStickY = 0.0f;
    float leftTrigger = 0.0f;
    float rightTrigger = 0.0f;
    uint64_t timestampNs = 0;
};

class GamepadSubsystem {
public:
    virtual ~GamepadSubsystem() = default;

    virtual void SetMuteWhenUnfocused(bool muteWhenUnfocused) = 0;
    virtual bool PollGamepad(uint32_t gamepadIndex, bool windowFocused,
                             GamepadState& outState) const = 0;
    virtual void SimulateGamepadState(uint32_t gamepadIndex, const GamepadState& state) = 0;
};

[[nodiscard]] Result CreateInputController(std::unique_ptr<InputController>& out);
[[nodiscard]] Result CreateGamepadSubsystem(std::unique_ptr<GamepadSubsystem>& out);

}  // namespace rhi::platform
