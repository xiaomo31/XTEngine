#include "engine/rhi/platform/android_window_host.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <iostream>
#include <mutex>

#if defined(__ANDROID__) && defined(RHI_USE_ANDROID_NATIVE)
#include <android/asset_manager.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <jni.h>
#endif

namespace rhi::platform {

namespace {

struct BridgeState {
    mutable std::mutex mtx;
    std::condition_variable cv;
    void* nativeWindow = nullptr;
    void* inputQueue = nullptr;
    void* assetManager = nullptr;
    void* nativeActivity = nullptr;
    std::string internalDataPath;
    std::string nativeLibDir;
    bool destroyRequested = false;
    bool paused = false;
    bool focused = true;
    bool windowRecreated = false;
    bool windowResized = false;
    bool hadInitialWindow = false;
    VirtualTouchStickState stick{};
    uint64_t hapticCount = 0u;
    uint32_t lastHapticDurationMs = 0u;
};

BridgeState& State() {
    static BridgeState s;
    return s;
}

#if defined(__ANDROID__) && defined(RHI_USE_ANDROID_NATIVE)

uint32_t TranslateAndroidKeyCode(int32_t ak) noexcept {
    if (ak >= AKEYCODE_A && ak <= AKEYCODE_Z) {
        return static_cast<uint32_t>('A' + (ak - AKEYCODE_A));
    }
    if (ak >= AKEYCODE_0 && ak <= AKEYCODE_9) {
        return static_cast<uint32_t>('0' + (ak - AKEYCODE_0));
    }
    switch (ak) {
        case AKEYCODE_SPACE: return 32u;
        case AKEYCODE_TAB: return 258u;
        case AKEYCODE_ESCAPE:
        case AKEYCODE_BACK: return 256u;
        case AKEYCODE_DPAD_RIGHT: return 262u;
        case AKEYCODE_DPAD_LEFT: return 263u;
        case AKEYCODE_DPAD_DOWN: return 264u;
        case AKEYCODE_DPAD_UP: return 265u;
        case AKEYCODE_SHIFT_LEFT: return 340u;
        case AKEYCODE_SHIFT_RIGHT: return 344u;
        case AKEYCODE_EQUALS:
        case AKEYCODE_PLUS: return static_cast<uint32_t>('=');
        case AKEYCODE_MINUS: return static_cast<uint32_t>('-');
        case AKEYCODE_DEL:
        case AKEYCODE_FORWARD_DEL: return 261u;
        default: return 0u;
    }
}

class AndroidNativeWindowHost final : public WindowHost {
public:
    Result Init(const WindowDesc& desc) {
        title_ = desc.title ? desc.title : "XTEngine Android";
        allowHighDpi_ = desc.allowHighDpi;
        auto& br = AndroidNativeBridge::Instance();
        void* win = br.WaitForInitialWindow(15000u);
        if (!win) {
            return Result::Failure(ErrorCode::Timeout,
                                   "Timed out waiting for Android ANativeWindow");
        }
        UpdateDimensionsFromWindow(win);
        flags_.focused = br.IsFocused();
        flags_.minimized = false;
        flags_.decorated = false;
        return Result::Success();
    }

    WindowBackend GetBackend() const override { return WindowBackend::NativeAndroid; }

    void PollEvents() override {
        auto& br = AndroidNativeBridge::Instance();
        flags_.focused = br.IsFocused();

        void* curWin = br.GetCurrentWindow();
        if (!curWin) {
            flags_.minimized = true;
            // Clear active touch stick if window disappeared
            VirtualTouchStickState zero{};
            br.SetVirtualStick(zero);
            stickPointerId_ = -1;
            camPointerId_ = -1;
            return;
        }
        flags_.minimized = false;

        if (br.ConsumeWindowRecreated()) {
            surfaceRecreated_ = true;
            resized_ = true;
            geometryConfigured_ = false;
            UpdateDimensionsFromWindow(curWin);
        } else if (br.ConsumeWindowResized()) {
            resized_ = true;
            geometryConfigured_ = false;
            UpdateDimensionsFromWindow(curWin);
        }

        // Drain Android AInputQueue events (multi-touch + external keyboard/gamepad)
        void* rawQueue = br.GetCurrentInputQueue();
        if (rawQueue) {
            auto* queue = static_cast<AInputQueue*>(rawQueue);
            AInputEvent* ev = nullptr;
            while (AInputQueue_getEvent(queue, &ev) >= 0) {
                if (AInputQueue_preDispatchEvent(queue, ev)) {
                    continue;
                }
                const int32_t handled = HandleInputEvent(ev);
                AInputQueue_finishEvent(queue, ev, handled);
            }
        }

        for (auto& cb : pollCallbacks_) {
            if (cb) cb();
        }
    }

    bool ShouldClose() const override {
        return AndroidNativeBridge::Instance().IsDestroyRequested();
    }

    Extent2D GetFramebufferSize() const override {
        if (flags_.minimized || !AndroidNativeBridge::Instance().GetCurrentWindow()) {
            return {0u, 0u};
        }
        return physSize_;
    }

    Extent2D GetLogicalSize() const override {
        if (flags_.minimized || !AndroidNativeBridge::Instance().GetCurrentWindow()) {
            return {0u, 0u};
        }
        return logicalSize_;
    }

    float GetDpiScale() const override { return dpiScale_; }

    bool ConsumeResized() override {
        const bool r = resized_;
        resized_ = false;
        return r;
    }

    bool ConsumeSurfaceRecreated() override {
        const bool r = surfaceRecreated_;
        surfaceRecreated_ = false;
        return r;
    }

    bool IsSurfaceAvailable() const override {
        return AndroidNativeBridge::Instance().GetCurrentWindow() != nullptr &&
               !AndroidNativeBridge::Instance().IsPaused();
    }

    WindowStateFlags GetStateFlags() const override { return flags_; }
    WindowMode GetWindowMode() const override { return WindowMode::BorderlessFullscreen; }
    uint32_t GetDisplayIndex() const override { return 0u; }
    const char* GetTitle() const override { return title_.c_str(); }
    Result SetWindowMode(WindowMode, uint32_t) override { return Result::Success(); }
    void SetTitle(const char* title) override { title_ = title ? title : ""; }

    std::span<const char* const> GetRequiredVulkanExtensions() const override {
        static constexpr std::array<const char*, 2> kExts = {
            "VK_KHR_surface",
            "VK_KHR_android_surface",
        };
        return kExts;
    }

    Result CreateVulkanSurface(Device& device, void** outVkSurfaceKHR) override {
        void* win = AndroidNativeBridge::Instance().GetCurrentWindow();
        if (!win) {
            return Result::Failure(ErrorCode::SwapChainOutOfDate,
                                   "Android ANativeWindow not available");
        }
        NativeWindowDesc nwd{};
        nwd.system = NativeWindowSystem::Android;
        nwd.window = win;
        return CreateVulkanSurfaceFromNativeWindow(device, nwd, outVkSurfaceKHR);
    }

    NativeWindowDesc GetNativeWindowDesc() const override {
        return NativeWindowDesc{NativeWindowSystem::Android, nullptr,
                                AndroidNativeBridge::Instance().GetCurrentWindow()};
    }

    void RegisterPollCallback(std::function<void()> cb) override {
        if (cb) pollCallbacks_.push_back(std::move(cb));
    }
    void RegisterFocusLostCallback(std::function<void()> cb) override {
        if (cb) focusLostCallbacks_.push_back(std::move(cb));
    }
    void RegisterInputCallbacks(WindowInputCallbacks callbacks) override {
        inputCallbacks_ = std::move(callbacks);
    }
    void RegisterFileDropCallback(std::function<void(std::span<const std::string>)>) override {}
    void SetPointerLockState(bool locked) override { flags_.pointerLocked = locked; }
    void SetRawMouseState(bool active) override { flags_.rawMouseActive = active; }
    void SetHdrActiveState(bool active) override { flags_.hdrActive = active; }
    void SimulateResize(uint32_t w, uint32_t h) override {
        logicalSize_ = {w, h};
        resized_ = true;
    }
    void SimulateMinimize(bool m) override { flags_.minimized = m; }
    void SimulateDpiScale(float s) override { dpiScale_ = std::max(0.5f, s); }
    void SimulateFocus(bool f) override { flags_.focused = f; }
    void SetExclusiveFullscreenSupported(bool) override {}

private:
    void UpdateDimensionsFromWindow(void* rawWin) {
        auto* nw = static_cast<ANativeWindow*>(rawWin);
        const uint32_t rawW = static_cast<uint32_t>(std::max<int32_t>(1, ANativeWindow_getWidth(nw)));
        const uint32_t rawH = static_cast<uint32_t>(std::max<int32_t>(1, ANativeWindow_getHeight(nw)));
        // Capture physical display size for exact touch-to-buffer coordinate mapping before geometry cap
        if (!geometryConfigured_ || rawW > bufW_ + 16u || rawH > bufH_ + 16u) {
            screenW_ = rawW;
            screenH_ = rawH;
            constexpr uint32_t kTargetHeight = 720u;
            if (rawH > kTargetHeight) {
                const float aspect = static_cast<float>(rawW) / static_cast<float>(rawH);
                bufH_ = kTargetHeight;
                bufW_ = std::max<uint32_t>(320u, static_cast<uint32_t>(std::lround(aspect * kTargetHeight)) & ~1u);
                ANativeWindow_setBuffersGeometry(nw, static_cast<int32_t>(bufW_),
                                                 static_cast<int32_t>(bufH_), 0);
            } else {
                bufW_ = rawW;
                bufH_ = rawH;
            }
            geometryConfigured_ = true;
        }
        physSize_ = {bufW_, bufH_};
        logicalSize_ = {bufW_, bufH_};
        dpiScale_ = 1.0f;
        touchScaleX_ = static_cast<float>(bufW_) / static_cast<float>(std::max<uint32_t>(1u, screenW_));
        touchScaleY_ = static_cast<float>(bufH_) / static_cast<float>(std::max<uint32_t>(1u, screenH_));
    }

    int32_t HandleInputEvent(const AInputEvent* ev) {
        const int32_t type = AInputEvent_getType(ev);
        if (type == AINPUT_EVENT_TYPE_KEY) {
            const int32_t action = AKeyEvent_getAction(ev);
            const int32_t keyCode = AKeyEvent_getKeyCode(ev);
            if (keyCode == AKEYCODE_VOLUME_UP || keyCode == AKEYCODE_VOLUME_DOWN ||
                keyCode == AKEYCODE_VOLUME_MUTE) {
                return 0;  // Let Android system handle hardware volume buttons!
            }
            const uint32_t mapped = TranslateAndroidKeyCode(keyCode);
            if (mapped != 0u && inputCallbacks_.onKey) {
                const bool pressed = (action == AKEY_EVENT_ACTION_DOWN);
                const bool repeat = (AKeyEvent_getRepeatCount(ev) > 0);
                inputCallbacks_.onKey(mapped, 0u, pressed, repeat);
                return 1;
            }
            return 0;
        }
        if (type != AINPUT_EVENT_TYPE_MOTION) return 0;

        const int32_t fullAction = AMotionEvent_getAction(ev);
        const int32_t actionMasked = fullAction & AMOTION_EVENT_ACTION_MASK;
        const size_t actionIdx =
            static_cast<size_t>((fullAction & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
        const size_t ptrCount = AMotionEvent_getPointerCount(ev);
        const float logW = static_cast<float>(std::max<uint32_t>(1u, logicalSize_.width));
        const float logH = static_cast<float>(std::max<uint32_t>(1u, logicalSize_.height));

        auto updateStickFromPos = [&](float lx, float ly) {
            VirtualTouchStickState st = AndroidNativeBridge::Instance().GetVirtualStick();
            st.active = true;
            const float dx = lx - st.originX;
            const float dy = ly - st.originY;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const float clamped = std::min(dist, st.radius);
            const float nx = (dist > 1e-3f) ? (dx / dist) : 0.0f;
            const float ny = (dist > 1e-3f) ? (dy / dist) : 0.0f;
            st.knobX = st.originX + nx * clamped;
            st.knobY = st.originY + ny * clamped;
            st.axisX = std::clamp(dx / st.radius, -1.0f, 1.0f);
            st.axisY = std::clamp(-dy / st.radius, -1.0f, 1.0f);  // Up on screen = +forward
            AndroidNativeBridge::Instance().SetVirtualStick(st);
        };

        if (actionMasked == AMOTION_EVENT_ACTION_DOWN ||
            actionMasked == AMOTION_EVENT_ACTION_POINTER_DOWN) {
            if (actionIdx < ptrCount) {
                const int32_t pid = AMotionEvent_getPointerId(ev, actionIdx);
                const float lx = AMotionEvent_getX(ev, actionIdx) * touchScaleX_;
                const float ly = AMotionEvent_getY(ev, actionIdx) * touchScaleY_;
                const float normX = lx / logW;
                const float normY = ly / logH;

                // Bottom-left zone -> Virtual movement thumbstick (doesn't overlap top-left Play HUD)
                if (stickPointerId_ < 0 && normX < 0.28f && normY > 0.56f) {
                    stickPointerId_ = pid;
                    VirtualTouchStickState st{};
                    st.active = true;
                    st.originX = lx;
                    st.originY = ly;
                    st.knobX = lx;
                    st.knobY = ly;
                    st.radius = 74.0f;
                    AndroidNativeBridge::Instance().SetVirtualStick(st);
                } else if (camPointerId_ < 0) {
                    camPointerId_ = pid;
                    lastCamX_ = lx;
                    lastCamY_ = ly;
                    if (inputCallbacks_.onCursorPos) inputCallbacks_.onCursorPos(lx, ly);
                    if (inputCallbacks_.onMouseButton) {
                        inputCallbacks_.onMouseButton(0u, 0u, true, lx, ly);
                    }
                } else if (pinchPointerId_ < 0 && pid != camPointerId_) {
                    // E13: Second non-stick finger initiates two-finger pinch-to-zoom camera control
                    pinchPointerId_ = pid;
                    lastPinchX_ = lx;
                    lastPinchY_ = ly;
                    lastPinchDist_ =
                        std::hypot(lastPinchX_ - lastCamX_, lastPinchY_ - lastCamY_);
                    if (inputCallbacks_.onMouseButton) {
                        inputCallbacks_.onMouseButton(0u, 0u, false, lastCamX_, lastCamY_);
                    }
                }
            }
            return 1;
        }

        if (actionMasked == AMOTION_EVENT_ACTION_MOVE) {
            bool camMoved = false;
            float camDx = 0.0f;
            float camDy = 0.0f;
            for (size_t i = 0; i < ptrCount; ++i) {
                const int32_t pid = AMotionEvent_getPointerId(ev, i);
                const float lx = AMotionEvent_getX(ev, i) * touchScaleX_;
                const float ly = AMotionEvent_getY(ev, i) * touchScaleY_;
                if (pid == stickPointerId_) {
                    updateStickFromPos(lx, ly);
                } else if (pid == camPointerId_) {
                    camDx = lx - lastCamX_;
                    camDy = ly - lastCamY_;
                    lastCamX_ = lx;
                    lastCamY_ = ly;
                    camMoved = true;
                } else if (pid == pinchPointerId_) {
                    lastPinchX_ = lx;
                    lastPinchY_ = ly;
                }
            }
            if (camPointerId_ >= 0 && pinchPointerId_ >= 0) {
                const float curDist =
                    std::hypot(lastPinchX_ - lastCamX_, lastPinchY_ - lastCamY_);
                if (lastPinchDist_ > 4.0f && curDist > 4.0f) {
                    const float pinchDelta = (curDist - lastPinchDist_) * 0.020f;
                    if (std::fabs(pinchDelta) > 1e-4f && inputCallbacks_.onMouseWheel) {
                        inputCallbacks_.onMouseWheel(0.0f, pinchDelta);
                    }
                }
                lastPinchDist_ = curDist;
            } else if (camMoved) {
                if (inputCallbacks_.onCursorPos) inputCallbacks_.onCursorPos(lastCamX_, lastCamY_);
                if (inputCallbacks_.onRawMouseDelta && (camDx != 0.0f || camDy != 0.0f)) {
                    inputCallbacks_.onRawMouseDelta(camDx * 1.4f, camDy * 1.4f);
                }
            }
            return 1;
        }

        if (actionMasked == AMOTION_EVENT_ACTION_UP ||
            actionMasked == AMOTION_EVENT_ACTION_POINTER_UP ||
            actionMasked == AMOTION_EVENT_ACTION_CANCEL) {
            const bool isCancel = (actionMasked == AMOTION_EVENT_ACTION_CANCEL);
            const int32_t upPid =
                (!isCancel && actionIdx < ptrCount) ? AMotionEvent_getPointerId(ev, actionIdx) : -1;
            if (isCancel || upPid == stickPointerId_) {
                stickPointerId_ = -1;
                VirtualTouchStickState zero{};
                AndroidNativeBridge::Instance().SetVirtualStick(zero);
            }
            if (isCancel) {
                pinchPointerId_ = -1;
                lastPinchDist_ = 0.0f;
                if (camPointerId_ >= 0) {
                    camPointerId_ = -1;
                    if (inputCallbacks_.onMouseButton) {
                        inputCallbacks_.onMouseButton(0u, 0u, false, lastCamX_, lastCamY_);
                    }
                }
            } else if (upPid == pinchPointerId_) {
                pinchPointerId_ = -1;
                lastPinchDist_ = 0.0f;
            } else if (upPid == camPointerId_) {
                if (pinchPointerId_ >= 0) {
                    // Promote surviving pinch finger smoothly with zero camera jump
                    camPointerId_ = pinchPointerId_;
                    lastCamX_ = lastPinchX_;
                    lastCamY_ = lastPinchY_;
                    pinchPointerId_ = -1;
                    lastPinchDist_ = 0.0f;
                } else {
                    float lx = lastCamX_;
                    float ly = lastCamY_;
                    if (actionIdx < ptrCount) {
                        lx = AMotionEvent_getX(ev, actionIdx) * touchScaleX_;
                        ly = AMotionEvent_getY(ev, actionIdx) * touchScaleY_;
                    }
                    camPointerId_ = -1;
                    if (inputCallbacks_.onCursorPos) inputCallbacks_.onCursorPos(lx, ly);
                    if (inputCallbacks_.onMouseButton) {
                        inputCallbacks_.onMouseButton(0u, 0u, false, lx, ly);
                    }
                }
            }
            return 1;
        }
        return 0;
    }

    std::string title_;
    Extent2D physSize_{1280u, 720u};
    Extent2D logicalSize_{1280u, 720u};
    uint32_t screenW_ = 1280u;
    uint32_t screenH_ = 720u;
    uint32_t bufW_ = 1280u;
    uint32_t bufH_ = 720u;
    float touchScaleX_ = 1.0f;
    float touchScaleY_ = 1.0f;
    bool geometryConfigured_ = false;
    float dpiScale_ = 1.0f;
    bool allowHighDpi_ = true;
    bool resized_ = false;
    bool surfaceRecreated_ = false;
    WindowStateFlags flags_{};

    int32_t stickPointerId_ = -1;
    int32_t camPointerId_ = -1;
    int32_t pinchPointerId_ = -1;
    float lastCamX_ = 0.0f;
    float lastCamY_ = 0.0f;
    float lastPinchX_ = 0.0f;
    float lastPinchY_ = 0.0f;
    float lastPinchDist_ = 0.0f;

    std::vector<std::function<void()>> pollCallbacks_;
    std::vector<std::function<void()>> focusLostCallbacks_;
    WindowInputCallbacks inputCallbacks_{};
};

#endif

}  // namespace

AndroidNativeBridge& AndroidNativeBridge::Instance() {
    static AndroidNativeBridge s;
    return s;
}

void AndroidNativeBridge::Reset() {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.nativeWindow = nullptr;
    st.inputQueue = nullptr;
    st.assetManager = nullptr;
    st.nativeActivity = nullptr;
    st.internalDataPath.clear();
    st.nativeLibDir.clear();
    st.destroyRequested = false;
    st.paused = false;
    st.focused = true;
    st.windowRecreated = false;
    st.windowResized = false;
    st.hadInitialWindow = false;
    st.stick = {};
    st.hapticCount = 0u;
    st.lastHapticDurationMs = 0u;
}

void AndroidNativeBridge::SetPaths(std::string internalDataPath, std::string nativeLibDir,
                                   void* assetManager) {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.internalDataPath = std::move(internalDataPath);
    st.nativeLibDir = std::move(nativeLibDir);
    st.assetManager = assetManager;
}

void AndroidNativeBridge::SetNativeActivity(void* nativeActivity) {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.nativeActivity = nativeActivity;
}

void AndroidNativeBridge::OnNativeWindowCreated(void* nativeWindow) {
    auto& st = State();
    {
        std::lock_guard<std::mutex> lock(st.mtx);
        st.nativeWindow = nativeWindow;
        if (st.hadInitialWindow) {
            st.windowRecreated = true;
        } else {
            st.hadInitialWindow = true;
        }
        st.windowResized = true;
    }
    st.cv.notify_all();
}

void AndroidNativeBridge::OnNativeWindowDestroyed(void* nativeWindow) {
    auto& st = State();
    {
        std::lock_guard<std::mutex> lock(st.mtx);
        if (st.nativeWindow == nativeWindow || !nativeWindow) {
            st.nativeWindow = nullptr;
        }
    }
    st.cv.notify_all();
}

void AndroidNativeBridge::OnNativeWindowResized(void* nativeWindow) {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    if (nativeWindow) st.nativeWindow = nativeWindow;
    st.windowResized = true;
}

void AndroidNativeBridge::OnInputQueueCreated(void* inputQueue) {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.inputQueue = inputQueue;
}

void AndroidNativeBridge::OnInputQueueDestroyed(void* inputQueue) {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    if (st.inputQueue == inputQueue || !inputQueue) {
        st.inputQueue = nullptr;
    }
}

void AndroidNativeBridge::OnFocusChanged(bool focused) {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.focused = focused;
}

void AndroidNativeBridge::OnAppPause() {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.paused = true;
}

void AndroidNativeBridge::OnAppResume() {
    auto& st = State();
    {
        std::lock_guard<std::mutex> lock(st.mtx);
        st.paused = false;
    }
    st.cv.notify_all();
}

void AndroidNativeBridge::OnAppDestroy() {
    auto& st = State();
    {
        std::lock_guard<std::mutex> lock(st.mtx);
        st.destroyRequested = true;
        st.nativeWindow = nullptr;
    }
    st.cv.notify_all();
}

void* AndroidNativeBridge::WaitForInitialWindow(uint32_t timeoutMs) {
    auto& st = State();
    std::unique_lock<std::mutex> lock(st.mtx);
    (void)st.cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                         [&]() { return st.nativeWindow != nullptr || st.destroyRequested; });
    return st.nativeWindow;
}

void* AndroidNativeBridge::GetCurrentWindow() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.nativeWindow;
}

void* AndroidNativeBridge::GetCurrentInputQueue() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.inputQueue;
}

bool AndroidNativeBridge::IsDestroyRequested() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.destroyRequested;
}

bool AndroidNativeBridge::IsPaused() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.paused;
}

bool AndroidNativeBridge::IsFocused() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.focused;
}

bool AndroidNativeBridge::ConsumeWindowRecreated() {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    const bool v = st.windowRecreated;
    st.windowRecreated = false;
    return v;
}

bool AndroidNativeBridge::ConsumeWindowResized() {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    const bool v = st.windowResized;
    st.windowResized = false;
    return v;
}

std::string AndroidNativeBridge::GetInternalDataPath() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.internalDataPath;
}

std::string AndroidNativeBridge::GetNativeLibDir() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.nativeLibDir;
}

bool AndroidNativeBridge::ReadApkAsset(std::string_view relPath,
                                       std::vector<uint8_t>& outBytes) const {
#if defined(__ANDROID__) && defined(RHI_USE_ANDROID_NATIVE)
    void* mgrPtr = nullptr;
    {
        auto& st = State();
        std::lock_guard<std::mutex> lock(st.mtx);
        mgrPtr = st.assetManager;
    }
    if (!mgrPtr) return false;
    auto* mgr = static_cast<AAssetManager*>(mgrPtr);

    std::string clean(relPath);
    while (!clean.empty() && (clean.front() == '/' || clean.front() == '.')) {
        if (clean.rfind("./", 0) == 0) clean.erase(0, 2);
        else if (clean.front() == '/') clean.erase(0, 1);
        else break;
    }
    // Strip leading "assets/" prefix because APK assets/ root maps directly to AAssetManager root
    if (clean.rfind("assets/", 0) == 0) {
        clean.erase(0, 7);
    }

    AAsset* asset = AAssetManager_open(mgr, clean.c_str(), AASSET_MODE_BUFFER);
    if (!asset) return false;
    const off_t len = AAsset_getLength(asset);
    if (len < 0) {
        AAsset_close(asset);
        return false;
    }
    outBytes.resize(static_cast<size_t>(len));
    if (len > 0) {
        const int readN = AAsset_read(asset, outBytes.data(), static_cast<size_t>(len));
        if (readN != static_cast<int>(len)) {
            AAsset_close(asset);
            outBytes.clear();
            return false;
        }
    }
    AAsset_close(asset);
    return true;
#else
    (void)relPath;
    (void)outBytes;
    return false;
#endif
}

void AndroidNativeBridge::SetVirtualStick(const VirtualTouchStickState& stIn) {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.stick = stIn;
}

VirtualTouchStickState AndroidNativeBridge::GetVirtualStick() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.stick;
}

bool AndroidNativeBridge::TriggerHapticVibration(uint32_t durationMs, uint8_t amplitude) {
    const uint32_t clampedMs = std::clamp<uint32_t>(durationMs, 4u, 250u);
    const uint8_t clampedAmp = std::max<uint8_t>(1u, amplitude);
    void* actPtr = nullptr;
    {
        auto& st = State();
        std::lock_guard<std::mutex> lock(st.mtx);
        ++st.hapticCount;
        st.lastHapticDurationMs = clampedMs;
        actPtr = st.nativeActivity;
    }

#if defined(__ANDROID__) && defined(RHI_USE_ANDROID_NATIVE)
    if (!actPtr) return false;
    auto* activity = static_cast<ANativeActivity*>(actPtr);
    if (!activity->vm || !activity->clazz) return false;

    JNIEnv* env = nullptr;
    bool attachedHere = false;
    const jint envRes = activity->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (envRes == JNI_EDETACHED) {
        if (activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
            return false;
        }
        attachedHere = true;
    } else if (envRes != JNI_OK || !env) {
        return false;
    }

    bool ok = false;
    jclass ctxCls = env->GetObjectClass(activity->clazz);
    if (ctxCls) {
        jmethodID getSvc = env->GetMethodID(
            ctxCls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
        jstring svcName = env->NewStringUTF("vibrator");
        if (getSvc && svcName) {
            jobject vibrator = env->CallObjectMethod(activity->clazz, getSvc, svcName);
            if (!env->ExceptionCheck() && vibrator) {
                jclass vibCls = env->GetObjectClass(vibrator);
                jclass effCls = env->FindClass("android/os/VibrationEffect");
                if (env->ExceptionCheck()) {
                    env->ExceptionClear();
                    effCls = nullptr;
                }
                if (vibCls && effCls) {
                    jmethodID createOneShot = env->GetStaticMethodID(
                        effCls, "createOneShot", "(JI)Landroid/os/VibrationEffect;");
                    jmethodID vibrateEff = env->GetMethodID(
                        vibCls, "vibrate", "(Landroid/os/VibrationEffect;)V");
                    if (createOneShot && vibrateEff) {
                        jobject eff = env->CallStaticObjectMethod(
                            effCls, createOneShot, static_cast<jlong>(clampedMs),
                            static_cast<jint>(clampedAmp));
                        if (!env->ExceptionCheck() && eff) {
                            env->CallVoidMethod(vibrator, vibrateEff, eff);
                            if (!env->ExceptionCheck()) ok = true;
                            env->DeleteLocalRef(eff);
                        }
                    }
                    if (env->ExceptionCheck()) env->ExceptionClear();
                    env->DeleteLocalRef(effCls);
                } else if (vibCls) {
                    jmethodID vibrateLegacy = env->GetMethodID(vibCls, "vibrate", "(J)V");
                    if (vibrateLegacy) {
                        env->CallVoidMethod(vibrator, vibrateLegacy, static_cast<jlong>(clampedMs));
                        if (!env->ExceptionCheck()) ok = true;
                        else env->ExceptionClear();
                    }
                }
                if (vibCls) env->DeleteLocalRef(vibCls);
                env->DeleteLocalRef(vibrator);
            } else if (env->ExceptionCheck()) {
                env->ExceptionClear();
            }
        }
        if (svcName) env->DeleteLocalRef(svcName);
        env->DeleteLocalRef(ctxCls);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (attachedHere) {
        activity->vm->DetachCurrentThread();
    }
    return ok;
#else
    (void)actPtr;
    (void)clampedAmp;
    return true;
#endif
}

uint64_t AndroidNativeBridge::GetHapticTriggerCount() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.hapticCount;
}

uint32_t AndroidNativeBridge::GetLastHapticDurationMs() const {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mtx);
    return st.lastHapticDurationMs;
}

void AndroidNativeBridge::LogInfo(const char* tag, const char* msg) {
#if defined(__ANDROID__) && defined(RHI_USE_ANDROID_NATIVE)
    __android_log_print(ANDROID_LOG_INFO, tag ? tag : "XTEngine", "%s", msg ? msg : "");
#else
    std::cout << "[" << (tag ? tag : "XTEngine") << "] " << (msg ? msg : "") << "\n";
#endif
}

void AndroidNativeBridge::LogError(const char* tag, const char* msg) {
#if defined(__ANDROID__) && defined(RHI_USE_ANDROID_NATIVE)
    __android_log_print(ANDROID_LOG_ERROR, tag ? tag : "XTEngine", "%s", msg ? msg : "");
#else
    std::cerr << "[" << (tag ? tag : "XTEngine") << "] " << (msg ? msg : "") << "\n";
#endif
}

Result CreateAndroidNativeWindowHost(const WindowDesc& desc, std::unique_ptr<WindowHost>& out) {
#if defined(__ANDROID__) && defined(RHI_USE_ANDROID_NATIVE)
    auto host = std::make_unique<AndroidNativeWindowHost>();
    Result r = host->Init(desc);
    if (!r.ok()) return r;
    out = std::move(host);
    return Result::Success();
#else
    (void)desc;
    out.reset();
    return Result::Failure(ErrorCode::Unsupported,
                           "AndroidNativeWindowHost requires RHI_USE_ANDROID_NATIVE=1");
#endif
}

}  // namespace rhi::platform
