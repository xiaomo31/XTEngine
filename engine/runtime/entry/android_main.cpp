#include <android/asset_manager.h>
#include <android/native_activity.h>
#include <android/window.h>
#include <dlfcn.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/rhi/platform/android_window_host.h"
#include "engine/runtime/app_entry.h"

namespace {

struct AndroidActivityState {
    ANativeActivity* activity = nullptr;
    std::string internalDataPath;
    std::string nativeLibDir;
    std::thread engineThread;
    std::atomic<bool> engineFinished{false};
};

std::string DiscoverNativeLibDir(void* symbolAddr) {
    Dl_info info{};
    if (dladdr(symbolAddr, &info) != 0 && info.dli_fname && info.dli_fname[0] != '\0') {
        std::error_code ec;
        const std::filesystem::path p(info.dli_fname);
        if (p.has_parent_path()) {
            return p.parent_path().string();
        }
    }
    return {};
}

void ExtractAssetDirectory(AAssetManager* mgr, const char* apkSubDir,
                           const std::filesystem::path& dstRoot) {
    if (!mgr || !apkSubDir) return;
    AAssetDir* dir = AAssetManager_openDir(mgr, apkSubDir);
    if (!dir) return;

    const std::filesystem::path dstDir = dstRoot / "assets" / apkSubDir;
    std::error_code ec;
    std::filesystem::create_directories(dstDir, ec);

    const char* fileName = nullptr;
    while ((fileName = AAssetDir_getNextFileName(dir)) != nullptr) {
        const std::string apkRel = std::string(apkSubDir) + "/" + fileName;
        AAsset* asset = AAssetManager_open(mgr, apkRel.c_str(), AASSET_MODE_STREAMING);
        if (!asset) continue;

        const off_t assetLen = AAsset_getLength(asset);
        const std::filesystem::path outPath = dstDir / fileName;
        bool needWrite = true;
        if (assetLen >= 0 && std::filesystem::exists(outPath, ec)) {
            const auto existingSize = std::filesystem::file_size(outPath, ec);
            if (!ec && existingSize == static_cast<uintmax_t>(assetLen)) {
                needWrite = false;
            }
        }

        if (needWrite && assetLen >= 0) {
            std::vector<char> buf(static_cast<size_t>(assetLen));
            if (assetLen > 0) {
                const int readN = AAsset_read(asset, buf.data(), static_cast<size_t>(assetLen));
                if (readN == static_cast<int>(assetLen)) {
                    std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
                    if (ofs) {
                        ofs.write(buf.data(), static_cast<std::streamsize>(buf.size()));
                    }
                }
            }
        }
        AAsset_close(asset);
    }
    AAssetDir_close(dir);
}

void OnNativeWindowCreated(ANativeActivity*, ANativeWindow* window) {
    rhi::platform::AndroidNativeBridge::Instance().OnNativeWindowCreated(window);
}

void OnNativeWindowDestroyed(ANativeActivity*, ANativeWindow* window) {
    rhi::platform::AndroidNativeBridge::Instance().OnNativeWindowDestroyed(window);
}

void OnNativeWindowResized(ANativeActivity*, ANativeWindow* window) {
    rhi::platform::AndroidNativeBridge::Instance().OnNativeWindowResized(window);
}

void OnInputQueueCreated(ANativeActivity*, AInputQueue* queue) {
    rhi::platform::AndroidNativeBridge::Instance().OnInputQueueCreated(queue);
}

void OnInputQueueDestroyed(ANativeActivity*, AInputQueue* queue) {
    rhi::platform::AndroidNativeBridge::Instance().OnInputQueueDestroyed(queue);
}

void OnWindowFocusChanged(ANativeActivity*, int hasFocus) {
    rhi::platform::AndroidNativeBridge::Instance().OnFocusChanged(hasFocus != 0);
}

void OnPause(ANativeActivity*) {
    rhi::platform::AndroidNativeBridge::Instance().OnAppPause();
}

void OnResume(ANativeActivity*) {
    rhi::platform::AndroidNativeBridge::Instance().OnAppResume();
}

void OnDestroy(ANativeActivity* activity) {
    rhi::platform::AndroidNativeBridge::LogInfo("XTEngine", "NativeActivity onDestroy");
    rhi::platform::AndroidNativeBridge::Instance().OnAppDestroy();
    auto* state = static_cast<AndroidActivityState*>(activity->instance);
    if (state) {
        if (state->engineThread.joinable()) {
            state->engineThread.join();
        }
        delete state;
        activity->instance = nullptr;
    }
}

void RunEngineThread(AndroidActivityState* state) {
    auto& bridge = rhi::platform::AndroidNativeBridge::Instance();
    engine::runtime::GameEntryHooks hooks = engine::runtime::CreateGameEntry();
    const engine::runtime::GameDescriptor& desc = hooks.descriptor;

    rhi::platform::AndroidNativeBridge::LogInfo(
        "XTEngine", ("Engine thread starting | game=" + desc.id +
                     " | data=" + state->internalDataPath + " | libs=" + state->nativeLibDir)
                        .c_str());

    if (!hooks.createApp) {
        rhi::platform::AndroidNativeBridge::LogError(
            "XTEngine", "CreateGameEntry() did not provide a createApp factory");
        state->engineFinished.store(true, std::memory_order_release);
        return;
    }

    // E15: Prefer zero-extraction direct mount of single-file assets/<pakFileName> from APK.
    // Falls back to legacy ExtractAssetDirectory only if the pak archive is absent.
    const std::string pakName =
        desc.pakFileName.empty() ? std::string("game.xtpak") : desc.pakFileName;
    std::vector<uint8_t> apkPakBytes;
    if (state->activity && state->activity->assetManager) {
        AAsset* pakAsset =
            AAssetManager_open(state->activity->assetManager, pakName.c_str(), AASSET_MODE_BUFFER);
        if (pakAsset) {
            const off_t pakLen = AAsset_getLength(pakAsset);
            if (pakLen > 0) {
                apkPakBytes.resize(static_cast<size_t>(pakLen));
                const int readN =
                    AAsset_read(pakAsset, apkPakBytes.data(), static_cast<size_t>(pakLen));
                if (readN != static_cast<int>(pakLen)) {
                    apkPakBytes.clear();
                }
            }
            AAsset_close(pakAsset);
        }
        if (!apkPakBytes.empty()) {
            rhi::platform::AndroidNativeBridge::LogInfo(
                "XTEngine",
                ("E15: Direct-mounted " + pakName + " from APK (" +
                 std::to_string(apkPakBytes.size() / 1024u) + " KB, zero loose-file extraction)")
                    .c_str());
        } else {
            const std::filesystem::path dataRoot(state->internalDataPath);
            for (const std::string& subDir : desc.fallbackAssetDirs) {
                ExtractAssetDirectory(state->activity->assetManager, subDir.c_str(), dataRoot);
            }
        }
    }

    engine::runtime::EngineAppConfig cfg{};
    cfg.title = !desc.androidTitle.empty()
                    ? desc.androidTitle
                    : (!desc.title.empty() ? desc.title : std::string("XTEngine (Android)"));
    cfg.width = 1280u;
    cfg.height = 720u;
    cfg.dynamicEntityCapacity = 256u;
    cfg.showUiByDefault = true;
    cfg.enableEditor = true;
    cfg.startInPlayMode = true;
    cfg.enablePhysics = true;
    cfg.enableOceanBuoyancyReadback = true;
    cfg.enableAudio = true;

    if (hooks.configureApp) {
        hooks.configureApp(cfg);
    }

    // Apply Android-specific runtime invariants (W^X safe dlopen, pipeline cache, DRS, APK mounts).
    cfg.enableAssetHotReload = false;
    cfg.enableGameplayHotReload = false;
    cfg.enablePipelineCache = true;
    cfg.pipelineCacheVfsPath = "user://vk_pipeline_cache.bin";
    cfg.enableDynamicResolution = true;
    cfg.drsMinScale = 0.70f;
    cfg.targetRefreshHz = 60u;
    cfg.assetsMountRoot = state->internalDataPath;
    cfg.gameContentRoot = state->internalDataPath;
    cfg.userMountRoot = state->internalDataPath;
    cfg.autoMountPakBytes = std::move(apkPakBytes);
    cfg.autoMountPakLabel = "apk://" + pakName;
    if (!state->nativeLibDir.empty() && !desc.gameplayModuleName.empty()) {
        cfg.gameplayModulePath = state->nativeLibDir + "/" + desc.gameplayModuleName;
    }

    std::unique_ptr<engine::runtime::EngineApp> app = hooks.createApp();
    if (app && hooks.onAfterConfigure) {
        hooks.onAfterConfigure(*app, cfg);
    }
    const int rc = app ? app->Run(cfg) : 1;
    rhi::platform::AndroidNativeBridge::LogInfo(
        "XTEngine", ("Engine thread finished with code " + std::to_string(rc)).c_str());

    state->engineFinished.store(true, std::memory_order_release);
    if (!bridge.IsDestroyRequested() && state->activity) {
        ANativeActivity_finish(state->activity);
    }
}

}  // namespace

extern "C" __attribute__((visibility("default"))) void ANativeActivity_onCreate(
    ANativeActivity* activity, void* /*savedState*/, size_t /*savedStateSize*/) {
    if (!activity) return;

    ANativeActivity_setWindowFlags(activity,
                                   AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN, 0);

    auto* state = new AndroidActivityState();
    state->activity = activity;
    state->internalDataPath =
        (activity->internalDataPath && activity->internalDataPath[0] != '\0')
            ? std::string(activity->internalDataPath)
            : std::string(".");
    state->nativeLibDir = DiscoverNativeLibDir(reinterpret_cast<void*>(&ANativeActivity_onCreate));

    auto& bridge = rhi::platform::AndroidNativeBridge::Instance();
    bridge.Reset();
    bridge.SetPaths(state->internalDataPath, state->nativeLibDir, activity->assetManager);
    bridge.SetNativeActivity(activity);

    activity->instance = state;
    activity->callbacks->onNativeWindowCreated = OnNativeWindowCreated;
    activity->callbacks->onNativeWindowDestroyed = OnNativeWindowDestroyed;
    activity->callbacks->onNativeWindowResized = OnNativeWindowResized;
    activity->callbacks->onInputQueueCreated = OnInputQueueCreated;
    activity->callbacks->onInputQueueDestroyed = OnInputQueueDestroyed;
    activity->callbacks->onWindowFocusChanged = OnWindowFocusChanged;
    activity->callbacks->onPause = OnPause;
    activity->callbacks->onResume = OnResume;
    activity->callbacks->onDestroy = OnDestroy;

    state->engineThread = std::thread(RunEngineThread, state);
}
