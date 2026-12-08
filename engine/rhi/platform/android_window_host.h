#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "engine/rhi/platform/window_host.h"

namespace rhi::platform {

struct VirtualTouchStickState {
    bool active = false;
    float axisX = 0.0f;       // [-1, +1] left/right
    float axisY = 0.0f;       // [-1, +1] down/up (+1 = forward)
    float originX = 0.0f;     // Logical DIP coordinates
    float originY = 0.0f;
    float knobX = 0.0f;
    float knobY = 0.0f;
    float radius = 72.0f;
};

// Pure C++20 thread-safe bridge between Android NativeActivity UI thread callbacks and XTEngine thread.
// Strictly opaque void* handles keep zero <android/*.h> types in public headers (ENG-C-01).
class AndroidNativeBridge {
public:
    static AndroidNativeBridge& Instance();

    void Reset();
    void SetPaths(std::string internalDataPath, std::string nativeLibDir, void* assetManager);
    void SetNativeActivity(void* nativeActivity);

    // Lifecycle callbacks invoked on Android UI thread by ANativeActivity
    void OnNativeWindowCreated(void* nativeWindow);
    void OnNativeWindowDestroyed(void* nativeWindow);
    void OnNativeWindowResized(void* nativeWindow);
    void OnInputQueueCreated(void* inputQueue);
    void OnInputQueueDestroyed(void* inputQueue);
    void OnFocusChanged(bool focused);
    void OnAppPause();
    void OnAppResume();
    void OnAppDestroy();

    // Queries consumed on the Engine thread
    void* WaitForInitialWindow(uint32_t timeoutMs);
    void* GetCurrentWindow() const;
    void* GetCurrentInputQueue() const;
    bool IsDestroyRequested() const;
    bool IsPaused() const;
    bool IsFocused() const;
    bool ConsumeWindowRecreated();
    bool ConsumeWindowResized();

    std::string GetInternalDataPath() const;
    std::string GetNativeLibDir() const;
    bool ReadApkAsset(std::string_view relPath, std::vector<uint8_t>& outBytes) const;

    // Virtual left-bottom touch thumbstick state updated by AndroidNativeWindowHost::PollEvents
    void SetVirtualStick(const VirtualTouchStickState& st);
    VirtualTouchStickState GetVirtualStick() const;

    // E13: Native Android tactile micro-vibration via JNI Vibrator (records telemetry on all platforms)
    bool TriggerHapticVibration(uint32_t durationMs, uint8_t amplitude = 180u);
    uint64_t GetHapticTriggerCount() const;
    uint32_t GetLastHapticDurationMs() const;

    // Logs directly to Android logcat (or stdout fallback on non-Android)
    static void LogInfo(const char* tag, const char* msg);
    static void LogError(const char* tag, const char* msg);

private:
    AndroidNativeBridge() = default;
};

// Creates an Android ANativeWindow-backed WindowHost when compiled with RHI_USE_ANDROID_NATIVE=1
[[nodiscard]] Result CreateAndroidNativeWindowHost(const WindowDesc& desc,
                                                   std::unique_ptr<WindowHost>& out);

}  // namespace rhi::platform
