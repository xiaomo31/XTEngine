#include "engine/runtime/engine_app.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>

#include "engine/core/reflect.h"
#include "engine/rhi/platform/android_window_host.h"

namespace engine::runtime {

namespace {

constexpr uint32_t kKeyW = 'W';
constexpr uint32_t kKeyS = 'S';
constexpr uint32_t kKeyA = 'A';
constexpr uint32_t kKeyD = 'D';
constexpr uint32_t kKeyE = 'E';
constexpr uint32_t kKeyQ = 'Q';
constexpr uint32_t kKeyI = 'I';
constexpr uint32_t kKeyK = 'K';
constexpr uint32_t kKeyJ = 'J';
constexpr uint32_t kKeyL = 'L';
constexpr uint32_t kKeySpace = 32u;
constexpr uint32_t kKeyRight = 262u;
constexpr uint32_t kKeyLeft = 263u;
constexpr uint32_t kKeyDown = 264u;
constexpr uint32_t kKeyUp = 265u;
constexpr uint32_t kKeyShift = 340u;
constexpr uint32_t kKeyRShift = 344u;
constexpr uint32_t kKeyTab = 258u;
constexpr uint32_t kKeyEscape = 256u;

struct RuntimeInputState {
    bool keyW = false;
    bool keyS = false;
    bool keyA = false;
    bool keyD = false;
    bool keyE = false;
    bool keyQ = false;
    bool keyI = false;
    bool keyK = false;
    bool keyJ = false;
    bool keyL = false;
    bool keyUp = false;
    bool keyDown = false;
    bool keyLeft = false;
    bool keyRight = false;
    bool keySpace = false;
    bool keyShift = false;
    float mouseLogicalX = 0.0f;
    float mouseLogicalY = 0.0f;
    bool mouseLeftDown = false;
    bool mouseLeftPressed = false;
    bool mouseLeftReleased = false;
    float wheelDeltaY = 0.0f;
};

}  // namespace

EngineApp::~EngineApp() { ShutdownAll(); }

void EngineApp::SetUiVisible(bool visible) noexcept {
    uiVisible_ = visible;
    if (!uiVisible_ && sceneRenderer_) {
        sceneRenderer_->SetCustomOverlayVertices({});
    }
}

void EngineApp::SetTargetRefreshHz(uint32_t hz) noexcept {
    framePacer_.SetTargetRefreshHz(hz);
    config_.targetRefreshHz = framePacer_.GetTargetRefreshHz();
    if (sceneRenderer_) {
        sceneRenderer_->SetDrsBudget(framePacer_.GetRecommendedDrsBudgetMs(), config_.drsMinScale);
    }
}

void EngineApp::ToggleImmersiveHud() noexcept {
    (void)hudCollapse_.Toggle();
    (void)TriggerHaptic(HapticPattern::LightTap);
    if (sceneRenderer_) {
        sceneRenderer_->SetSuppressDefaultHudPanel(hudCollapse_.IsImmersive());
    }
}

void EngineApp::RestoreLoadedWorld() {
    worldPartition_.ResetRuntimeEntities(nullptr);
    cloth_.Reset(sceneRenderer_.get());
    if (sceneRenderer_) {
        bridge_.Reset(sceneRenderer_.get(), &assets_);
        sceneRenderer_->ResetParticles();
        sceneRenderer_->ResetWaterWake();
    }
    physics_.ResetRuntimeState();
    animSystem_.Reset();
    audio_.ResetWorldBindings();
    particles_.Reset();
    terrain_.Reset(&physics_);
    ai_.Reset();
    (void)world_.UpdateTransformHierarchy();
    world_.SnapshotPreviousTransforms();
    OnWorldRestored(world_);
    terrain_.SyncWorld(world_, config_.enablePhysics ? &physics_ : nullptr, sceneRenderer_.get());
    if (config_.enablePhysics) {
        physics_.SyncBroadphase(world_);
        ai_.BakeNavMesh(world_, physics_);
    }
    cloth_.Step(world_, 0.0f, &jobs_);
    cloth_.SyncToRenderer(world_, sceneRenderer_.get());
    animSystem_.Update(world_, 0.0f, config_.enablePhysics ? &physics_ : nullptr, nullptr);
}

void EngineApp::ShutdownAll() {
    netSession_.Stop(&world_);
    worldPartition_.Shutdown();
    dialogue_.ClearAll();
    xtScript_.ClearModules();
    scripts_.UnloadModule(&world_, &audio_, &debugUi_);
    audio_.Shutdown();
    if (sceneRenderer_) {
        OnShutdown(world_);
        cloth_.Reset(sceneRenderer_.get());
        bridge_.Reset(sceneRenderer_.get(), &assets_);
        assets_.Shutdown(sceneRenderer_.get());
        sceneRenderer_->ShutdownResources();
        sceneRenderer_.reset();
    } else {
        assets_.Shutdown(nullptr);
    }
    if (device_) {
        if (config_.enablePipelineCache && hasRealWindow_ && !config_.pipelineCacheVfsPath.empty()) {
            (void)PipelineCacheStore::SaveToVfs(*device_, vfs_, config_.pipelineCacheVfsPath,
                                                pipelineCacheReport_);
        }
        if (swapChain_.IsValid()) {
            (void)device_->Destroy(swapChain_);
            swapChain_ = {};
        }
        (void)device_->Shutdown();
        device_.reset();
    }
    powerSvc_.reset();
    textSvc_.reset();
    inputCtrl_.reset();
    displayMgr_.reset();
    host_.reset();
    jobs_.Shutdown();
}

int EngineApp::Run(const EngineAppConfig& config) {
    config_ = config;
    quitRequested_ = false;
    frameIndex_ = 0u;

    // 1. Core services: Reflection, JobSystem, VFS, FixedClock, AssetManager
    reflect::ReflectionRegistry::Instance().RegisterBuiltinComponents();
    jobs_.Initialize(config_.jobWorkerThreads);
    vfs_.Mount("assets://", config_.assetsMountRoot);
    vfs_.Mount("res://", config_.assetsMountRoot);
    if (!config_.gameContentRoot.empty()) {
        vfs_.Mount("game://", config_.gameContentRoot);
    } else {
        vfs_.Mount("game://", config_.assetsMountRoot);
    }
    vfs_.Mount("user://", config_.userMountRoot);
    if (!config_.autoMountPakBytes.empty()) {
        std::string pakErr;
        const std::string& pakLabel = config_.autoMountPakLabel.empty()
                                          ? std::string("memory://game.xtpak")
                                          : config_.autoMountPakLabel;
        if (vfs_.MountPakMemory(config_.autoMountPakBytes, "assets://", 20, pakLabel, &pakErr) !=
            0u) {
            (void)vfs_.MountPakMemory(config_.autoMountPakBytes, "res://", 20, pakLabel);
            (void)vfs_.MountPakMemory(config_.autoMountPakBytes, "game://", 20, pakLabel);
        } else {
            rhi::platform::AndroidNativeBridge::LogError(
                "XTEngine", ("MountPakMemory failed: " + pakErr).c_str());
        }
    } else if (!config_.autoMountPakPath.empty()) {
        std::string pakErr;
        if (vfs_.MountPak(config_.autoMountPakPath, "assets://", 20, &pakErr) != 0u) {
            (void)vfs_.MountPak(config_.autoMountPakPath, "res://", 20);
            (void)vfs_.MountPak(config_.autoMountPakPath, "game://", 20);
        }
    }
    scripts_.SetShadowDirectory(config_.enableGameplayHotReload
                                    ? (config_.userMountRoot + "/.hotreload")
                                    : std::string{});
    if (rhi::platform::AndroidNativeBridge::Instance().GetInternalDataPath().size() > 0u) {
        vfs_.SetExternalReader("assets://", [](std::string_view rel, std::vector<uint8_t>& out) {
            return rhi::platform::AndroidNativeBridge::Instance().ReadApkAsset(rel, out);
        });
        vfs_.SetExternalReader("res://", [](std::string_view rel, std::vector<uint8_t>& out) {
            return rhi::platform::AndroidNativeBridge::Instance().ReadApkAsset(rel, out);
        });
        vfs_.SetExternalReader("game://", [](std::string_view rel, std::vector<uint8_t>& out) {
            return rhi::platform::AndroidNativeBridge::Instance().ReadApkAsset(rel, out);
        });
    }
    clock_ = engine::FixedClock(config_.fixedDeltaSeconds);
    assets_.Initialize(jobs_, vfs_, config_.enableAssetHotReload);
    (void)sdfFont_.LoadDefaultSystemFonts();

    // 2. Platform WindowHost & services
    rhi::platform::WindowDesc winDesc{};
    winDesc.width = config_.width;
    winDesc.height = config_.height;
    winDesc.title = config_.title.c_str();
    winDesc.headlessMaxFrames = config_.headlessMaxFrames;

#if defined(RHI_USE_ANDROID_NATIVE)
    auto logErr = [](const std::string& m) {
        rhi::platform::AndroidNativeBridge::LogError("XTEngine", m.c_str());
    };
    auto logInf = [](const std::string& m) {
        rhi::platform::AndroidNativeBridge::LogInfo("XTEngine", m.c_str());
    };
#else
    auto logErr = [](const std::string& m) { std::cerr << "[XTEngine] " << m << "\n"; };
    auto logInf = [](const std::string& m) { std::cout << "[XTEngine] " << m << "\n"; };
#endif

    rhi::Result r = rhi::platform::CreateWindowHost(winDesc, host_);
    if (!r.ok()) {
        logErr(std::string("CreateWindowHost failed: ") + r.message);
        ShutdownAll();
        return 1;
    }

    if (!rhi::platform::CreateDisplayManager(displayMgr_).ok() ||
        !rhi::platform::CreateInputController(inputCtrl_).ok() ||
        !rhi::platform::CreateTextAndClipboardService(textSvc_).ok() ||
        !rhi::platform::CreatePlatformPowerAndPresent(powerSvc_).ok()) {
        logErr("Failed to initialize platform services");
        ShutdownAll();
        return 1;
    }

    hasRealWindow_ = (host_->GetBackend() != rhi::platform::WindowBackend::Headless);
    uiVisible_ = config_.showUiByDefault && hasRealWindow_;
    inputCtrl_->AttachWindow(*host_);
    textSvc_->AttachWindow(*host_, inputCtrl_.get());
    (void)inputCtrl_->SetRawMouseInput(*host_, true);

    rhi::platform::PowerAndDisplayPolicy powerPolicy{};
    powerPolicy.preventScreensaver = true;
    powerPolicy.preventSystemSleep = true;
    powerPolicy.pauseOnFocusLost = true;
    (void)powerSvc_->ApplyPowerPolicy(powerPolicy);

    // 3. RHI Device & SwapChain
    rhi::DeviceDesc devDesc{};
    devDesc.framesInFlight = 2;
    devDesc.enableStats = true;
    devDesc.appName = config_.title.c_str();
    if (hasRealWindow_) {
        devDesc.backend = rhi::BackendType::Vulkan;
        devDesc.enablePresentation = true;
        devDesc.requiredInstanceExtensions = host_->GetRequiredVulkanExtensions();
    } else {
        devDesc.backend = rhi::BackendType::Null;
    }
    const std::array<rhi::QueueType, 2> reqQueues{
        rhi::QueueType::Graphics,
        rhi::QueueType::Compute,
    };
    devDesc.requestedQueues = reqQueues;

    r = rhi::CreateDevice(devDesc, device_);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        devDesc.requestedQueues = {};
        r = rhi::CreateDevice(devDesc, device_);
    }
    if (!r.ok()) {
        logErr(std::string("CreateDevice failed: ") + r.message);
        ShutdownAll();
        return 1;
    }

    // E13: Load persistent Vulkan PipelineCache before any pipeline creation (ENG-C-15 self-healing)
    framePacer_.SetTargetRefreshHz(config_.targetRefreshHz);
    pipelineCacheReport_ = {};
    if (config_.enablePipelineCache && hasRealWindow_ && !config_.pipelineCacheVfsPath.empty()) {
        (void)PipelineCacheStore::LoadFromVfs(*device_, vfs_, config_.pipelineCacheVfsPath,
                                              pipelineCacheReport_);
    }

    const bool isAndroidNative =
        (host_->GetBackend() == rhi::platform::WindowBackend::NativeAndroid);
    const rhi::Extent2D fbSize = host_->GetFramebufferSize();
    rhi::SwapChainDesc scDesc{};
    scDesc.width = std::max<uint32_t>(1u, fbSize.width);
    scDesc.height = std::max<uint32_t>(1u, fbSize.height);
    scDesc.imageCount = isAndroidNative ? 3u : 2u;
    scDesc.presentMode = rhi::PresentMode::Fifo;
    scDesc.format = (hasRealWindow_ && !isAndroidNative) ? rhi::Format::BGRA8Unorm
                                                         : rhi::Format::RGBA8Unorm;
    if (hasRealWindow_) {
        void* opaqueSurface = nullptr;
        r = host_->CreateVulkanSurface(*device_, &opaqueSurface);
        if (!r.ok()) {
            logErr(std::string("CreateVulkanSurface failed: ") + r.message);
            ShutdownAll();
            return 1;
        }
        bool canPresent = false;
        r = rhi::platform::CheckQueueSurfaceSupport(*device_, rhi::QueueType::Graphics,
                                                    opaqueSurface, &canPresent);
        if (!r.ok() || !canPresent) {
            logErr("Graphics queue cannot present to surface");
            rhi::platform::DestroyVulkanSurface(*device_, opaqueSurface);
            ShutdownAll();
            return 1;
        }
        scDesc.nativeSurface = opaqueSurface;
        scDesc.ownsSurface = true;
    }
    r = device_->CreateSwapChain(scDesc, swapChain_);
    if (!r.ok()) {
        logErr(std::string("CreateSwapChain failed: ") + r.message);
        ShutdownAll();
        return 1;
    }

    // 4. SceneRenderer with Dynamic Entity Pool enabled by default
    renderer::SceneRendererConfig renderCfg{};
    renderCfg.enableDynamicEntityPool = true;
    renderCfg.dynamicEntityCapacity = std::clamp(config_.dynamicEntityCapacity, 16u, 4096u);
    renderCfg.enableBindlessMaterials = true;
    renderCfg.enableIbl = true;
    renderCfg.enableSkybox = true;
    renderCfg.enableNormalMapping = true;
    renderCfg.enableClusteredLighting = true;
    renderCfg.enablePointLights = true;
    renderCfg.enableCsmShadows = true;
    renderCfg.enableRayTracedShadows = true;
    renderCfg.enableGtao = true;
    renderCfg.enableSsr = true;
    renderCfg.enableBloom = true;
    renderCfg.enableTaa = true;
    renderCfg.enableAutoExposure = true;
    renderCfg.enableVisBuffer = true;
    renderCfg.enableAtmosphere = true;
    renderCfg.enableVolumetricClouds = true;
    renderCfg.enableOcean = true;
    renderCfg.enableParticles = true;
    renderCfg.enableTerrain = true;
    renderCfg.enableGpuProfiler = true;
    renderCfg.showProfilerHud = true;
    renderCfg.enableHudOverlay = true;
    renderCfg.enableDynamicResolution = config_.enableDynamicResolution;
    renderCfg.drsMinScale = std::clamp(config_.drsMinScale, 0.5f, 1.0f);
    renderCfg.drsTargetFrameMs = framePacer_.GetRecommendedDrsBudgetMs();
    OnConfigureRenderer(renderCfg);

    const auto srInitStart = std::chrono::steady_clock::now();
    sceneRenderer_ = std::make_unique<renderer::SceneRenderer>(*device_, swapChain_, renderCfg);
    r = sceneRenderer_->Initialize();
    if (!r.ok()) {
        logErr(std::string("SceneRenderer::Initialize failed: ") + r.message);
        ShutdownAll();
        return 1;
    }
    pipelineCacheReport_.initDurationMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - srInitStart)
            .count();
    if (config_.enablePipelineCache && hasRealWindow_ && !config_.pipelineCacheVfsPath.empty()) {
        (void)PipelineCacheStore::SaveToVfs(*device_, vfs_, config_.pipelineCacheVfsPath,
                                            pipelineCacheReport_);
    }

    std::string initSummary =
        std::string("Device: ") + device_->GetAdapterInfo().name +
        " | Surface=" + std::to_string(scDesc.width) + "x" + std::to_string(scDesc.height) +
        " | Workers=" + std::to_string(jobs_.GetWorkerCount()) +
        " | DynamicPool=" + std::to_string(sceneRenderer_->GetDynamicEntityCapacity()) +
        " | Meshes=" + std::to_string(sceneRenderer_->GetDynamicMeshCount()) +
        " | VisBuf=" + (sceneRenderer_->IsVisBufferActive() ? "ON" : "OFF") +
        " | Clouds=" + (sceneRenderer_->IsVolumetricCloudsActive() ? "ON" : "OFF") +
        " | Ocean=" + (sceneRenderer_->IsOceanActive() ? "ON" : "OFF") +
        " | Particles=" + (sceneRenderer_->IsParticlesActive() ? "ON" : "OFF") +
        " | PCache=" + pipelineCacheReport_.StateLabel() + "(" +
        std::to_string(pipelineCacheReport_.savedBytes / 1024u) + "KB," +
        std::to_string(static_cast<int>(pipelineCacheReport_.initDurationMs)) + "ms)";

    // 4b. E6 3D Spatial Audio Engine (AAudio/ALSA hardware in real window, Null in headless CI)
    if (config_.enableAudio) {
        audio::AudioEngineConfig aCfg{};
        aCfg.sampleRate = 48000u;
        aCfg.backend = hasRealWindow_ ? audio::AudioBackendPreference::Auto
                                      : audio::AudioBackendPreference::ForceNull;
        aCfg.registerBuiltinSoundBank = true;
        (void)audio_.Initialize(aCfg);
        const auto aSt = audio_.GetStats();
        initSummary +=
            " | Audio=" + aSt.backendName + "(" + std::to_string(aSt.sampleRate) + "Hz)";
    }
    const auto mountedPaks = vfs_.GetMountedPaks();
    if (!mountedPaks.empty()) {
        initSummary += " | Pak=" + mountedPaks.front().sourceLabel + "(" +
                       std::to_string(mountedPaks.front().entryCount) + " files)";
    }
    logInf(initSummary);

    // Wire E5 Animation Event -> E6 3D Spatial Audio one-shots + E14 Wet Beach Footprint Decals
    events_.Subscribe<animation::AnimationEventNotification>(
        [this](const animation::AnimationEventNotification& n) {
            Vec3 pos{};
            Quat rot = Quat::Identity();
            if (const auto* tr = world_.TryGet<ecs::TransformComponent>(n.entity)) {
                pos = tr->worldMatrix.ExtractTranslation();
                rot = tr->rotation;
            }
            if (n.event.eventName == "FootstepL" || n.event.eventName == "FootstepR") {
                if (audio_.IsInitialized()) {
                    const float pitch = (n.event.eventName == "FootstepL") ? 0.96f : 1.05f;
                    (void)audio_.PlayOneShot3D("FootstepWood", pos, 0.72f, pitch,
                                               audio::AudioBus::Sfx);
                }
                // E14: Spawn timed wet beach footprint decal when stepping on sandy island shoreline
                if (config_.enablePhysics && sceneRenderer_ && sceneRenderer_->IsDecalsActive()) {
                    float groundY = 0.0f;
                    Vec3 groundN{0.0f, 1.0f, 0.0f};
                    if (physics_.SampleTerrainHeight(pos.x, pos.z, groundY, groundN)) {
                        const float waterY = sceneRenderer_->GetConfig().oceanWaterLevel;
                        const float relH = groundY - waterY;
                        if (relH > -0.15f && relH < 3.4f && std::fabs(pos.y - groundY) < 1.35f) {
                            // Cap rolling footprint decals to 48 to prevent unbounded entity growth
                            ecs::EntityId oldestFp = ecs::kInvalidEntity;
                            float oldestAge = -1.0f;
                            uint32_t fpCount = 0u;
                            world_.ForEach<ecs::DecalComponent>(
                                [&](ecs::EntityId de, const ecs::DecalComponent& dc) {
                                    if (dc.type == ecs::DecalType::WetFootprint &&
                                        dc.lifetimeSec > 0.0f) {
                                        ++fpCount;
                                        if (dc.ageSec > oldestAge) {
                                            oldestAge = dc.ageSec;
                                            oldestFp = de;
                                        }
                                    }
                                });
                            if (fpCount >= 48u && oldestFp != ecs::kInvalidEntity) {
                                world_.DestroyEntity(oldestFp);
                            }

                            const float sideSign = (n.event.eventName == "FootstepL") ? -0.14f : 0.14f;
                            const Mat3 rMat = Mat3::FromQuat(rot);
                            const Vec3 right = rMat.MultiplyVec({1.0f, 0.0f, 0.0f});
                            const Vec3 fpPos = {pos.x + right.x * sideSign, groundY + 0.02f,
                                                pos.z + right.z * sideSign};
                            const ecs::EntityId fpEnt = world_.CreateEntity("WetFootprint");
                            auto& fTr = world_.Emplace<ecs::TransformComponent>(fpEnt);
                            fTr.SetPosition(fpPos);
                            fTr.SetRotation(rot);
                            auto& fDec = world_.Emplace<ecs::DecalComponent>(fpEnt);
                            fDec.type = ecs::DecalType::WetFootprint;
                            fDec.extents = {0.16f, 0.22f, 0.26f};
                            fDec.tintColor[0] = 0.14f;
                            fDec.tintColor[1] = 0.11f;
                            fDec.tintColor[2] = 0.08f;
                            fDec.tintColor[3] = 0.78f;
                            fDec.lifetimeSec = 18.0f;
                            fDec.fadeOutSec = 3.5f;
                            fDec.roughnessOverride = 0.18f;
                        }
                    }
                }
            } else if (n.event.eventName == "SwimStroke") {
                if (audio_.IsInitialized()) {
                    (void)audio_.PlayOneShot3D("WaterSplash", pos, 0.58f, 1.0f, audio::AudioBus::Sfx);
                }
            }
        });

    // 5. Populate initial ECS world, configure Editor/Physics/Animation & perform initial bridge sync
    physics_.ResetRuntimeState();
    animSystem_.Reset();
    audio_.ResetWorldBindings();
    particles_.Reset();
    terrain_.Reset(&physics_);
    ai_.Reset();
    scripts_.SetParticleSystem(&particles_);
    xtScript_.SetHostContext(
        {&world_, &vfs_, &audio_, &particles_, &quests_, &dialogue_, &debugUi_});
    lastOceanFieldGen_ = 0u;
    if (config_.enablePhysics && config_.enableOceanBuoyancyReadback &&
        sceneRenderer_->IsOceanActive()) {
        sceneRenderer_->SetOceanHeightReadbackEnabled(true, 2u);
    }
    editor_.SetEnabled(config_.enableEditor);
    editor_.SetWorldRestoredCallback([this](ecs::World& w) {
        worldPartition_.ResetRuntimeEntities(nullptr);
        cloth_.Reset(sceneRenderer_.get());
        physics_.ResetRuntimeState();
        animSystem_.Reset();
        audio_.ResetWorldBindings();
        particles_.Reset();
        terrain_.Reset(&physics_);
        ai_.Reset();
        if (sceneRenderer_) {
            sceneRenderer_->ResetParticles();
            sceneRenderer_->ResetWaterWake();
        }
        OnWorldRestored(w);
        terrain_.SyncWorld(w, config_.enablePhysics ? &physics_ : nullptr, sceneRenderer_.get());
        if (config_.enablePhysics) {
            physics_.SyncBroadphase(w);
            ai_.BakeNavMesh(w, physics_);
        }
        animSystem_.Update(w, 0.0f, config_.enablePhysics ? &physics_ : nullptr, nullptr);
    });
    scripts_.SetWorldRestoredCallback([this](ecs::World& w) {
        worldPartition_.ResetRuntimeEntities(nullptr);
        cloth_.Reset(sceneRenderer_.get());
        if (sceneRenderer_) {
            bridge_.Reset(sceneRenderer_.get(), &assets_);
            sceneRenderer_->ResetParticles();
            sceneRenderer_->ResetWaterWake();
        }
        physics_.ResetRuntimeState();
        animSystem_.Reset();
        audio_.ResetWorldBindings();
        particles_.Reset();
        terrain_.Reset(&physics_);
        ai_.Reset();
        OnWorldRestored(w);
        terrain_.SyncWorld(w, config_.enablePhysics ? &physics_ : nullptr, sceneRenderer_.get());
        if (config_.enablePhysics) {
            physics_.SyncBroadphase(w);
            ai_.BakeNavMesh(w, physics_);
        }
        animSystem_.Update(w, 0.0f, config_.enablePhysics ? &physics_ : nullptr, nullptr);
    });
    OnInit(world_);
    (void)world_.UpdateTransformHierarchy();
    world_.SnapshotPreviousTransforms();
    terrain_.SyncWorld(world_, config_.enablePhysics ? &physics_ : nullptr, sceneRenderer_.get());
    if (!config_.gameplayModulePath.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(config_.gameplayModulePath, ec)) {
            if (scripts_.LoadModule(config_.gameplayModulePath, world_, &audio_, &debugUi_)) {
                const auto sc = scripts_.GetStats(&world_);
                std::cout << "[XTEngine] Loaded Gameplay Module: " << sc.moduleName << " v"
                          << sc.moduleVersion << " (" << sc.activeScriptEntities
                          << " active script entities)\n";
            }
        }
    }
    if (config_.enablePhysics) {
        physics_.SyncBroadphase(world_);
        ai_.BakeNavMesh(world_, physics_);
    }
    animSystem_.Update(world_, 0.0f, config_.enablePhysics ? &physics_ : nullptr, nullptr);
    if (config_.enableEditor && config_.startInPlayMode) {
        (void)editor_.EnterPie(world_, nullptr);
    }
    (void)assets_.PumpMainThreadUploads(sceneRenderer_.get(), config_.assetUploadBudgetMs);
    lastBridgeStats_ = bridge_.Sync(world_, 1.0f, *sceneRenderer_, config_.syncEcsPrimaryCamera,
                                    &assets_, &particles_, static_cast<float>(config_.fixedDeltaSeconds));

    // 6. Main Engine Loop: Poll -> FixedClock Steps -> Variable Update -> UI -> Bridge Sync -> Render
    RuntimeInputState inputState{};
    auto prevTime = std::chrono::steady_clock::now();

    while (!quitRequested_) {
        host_->PollEvents();
        if (host_->ShouldClose()) break;
        if (config_.maxFrames > 0u && frameIndex_ >= config_.maxFrames) break;

        const auto frameStart = std::chrono::steady_clock::now();
        const auto now = frameStart;
        float dtSeconds = std::chrono::duration<float>(now - prevTime).count();
        prevTime = now;
        if (!hasRealWindow_ || dtSeconds <= 0.0f || dtSeconds > 0.25f) {
            dtSeconds = static_cast<float>(config_.fixedDeltaSeconds);
        }

        if (!host_->IsSurfaceAvailable()) {
            // E13 (ENG-C-15): Clean background pause — drain GPU tokens, persist PipelineCache,
            // mute audio & release swapchain cleanly with zero leak and zero WaitIdle
            if (isAndroidNative && swapChain_.IsValid()) {
                sceneRenderer_->DrainInFlightFrames();
                if (config_.enablePipelineCache && !config_.pipelineCacheVfsPath.empty()) {
                    (void)PipelineCacheStore::SaveToVfs(*device_, vfs_,
                                                        config_.pipelineCacheVfsPath,
                                                        pipelineCacheReport_);
                }
                (void)device_->Destroy(swapChain_);
                swapChain_ = {};
                sceneRenderer_->SetSwapChain({});
            }
            if (config_.enableAudio && audio_.IsInitialized() && !audioPausedByBackground_) {
                prePauseAudioMuted_ = audio_.GetStats().masterMuted;
                audio_.SetBusMuted(audio::AudioBus::Master, true);
                audioPausedByBackground_ = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            prevTime = std::chrono::steady_clock::now();
            continue;
        }

        if (audioPausedByBackground_ && config_.enableAudio && audio_.IsInitialized()) {
            audio_.SetBusMuted(audio::AudioBus::Master, prePauseAudioMuted_);
            audioPausedByBackground_ = false;
        }

        if (hasRealWindow_ &&
            (host_->ConsumeSurfaceRecreated() || (isAndroidNative && !swapChain_.IsValid()))) {
            if (swapChain_.IsValid()) {
                sceneRenderer_->DrainInFlightFrames();
                (void)device_->Destroy(swapChain_);
                swapChain_ = {};
            }
            void* newSurf = nullptr;
            if (host_->CreateVulkanSurface(*device_, &newSurf).ok() && newSurf) {
                const rhi::Extent2D sz = host_->GetFramebufferSize();
                rhi::SwapChainDesc recDesc{};
                recDesc.width = std::max<uint32_t>(1u, sz.width);
                recDesc.height = std::max<uint32_t>(1u, sz.height);
                recDesc.imageCount = isAndroidNative ? 3u : 2u;
                recDesc.presentMode = rhi::PresentMode::Fifo;
                recDesc.format = isAndroidNative ? rhi::Format::RGBA8Unorm : rhi::Format::BGRA8Unorm;
                recDesc.nativeSurface = newSurf;
                recDesc.ownsSurface = true;
                if (device_->CreateSwapChain(recDesc, swapChain_).ok()) {
                    sceneRenderer_->SetSwapChain(swapChain_);
                    sceneRenderer_->OnResize(recDesc.width, recDesc.height);
                } else {
                    rhi::platform::DestroyVulkanSurface(*device_, newSurf);
                }
            }
            prevTime = std::chrono::steady_clock::now();
            continue;
        }

        rhi::SwapChain* sc = device_->GetSwapChain(swapChain_);
        if (!sc) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }
        if (host_->ConsumeResized()) {
            const rhi::Extent2D sz = host_->GetFramebufferSize();
            if (sz.width > 0u && sz.height > 0u) {
                (void)sc->Resize(sz.width, sz.height);
                sceneRenderer_->OnResize(sz.width, sz.height);
            }
        }
        const rhi::Extent2D curExtent = sc->GetExtent();
        if (curExtent.width == 0u || curExtent.height == 0u) {
            continue;
        }

        // Gather frame input events
        renderer::scene::CameraInputState camInput{};
        inputState.mouseLeftPressed = false;
        inputState.mouseLeftReleased = false;
        inputState.wheelDeltaY = 0.0f;

        for (const auto& ev : inputCtrl_->GetEvents()) {
            switch (ev.type) {
                case rhi::platform::InputEventType::FocusLost:
                    inputState.keyW = inputState.keyS = inputState.keyA = inputState.keyD = false;
                    inputState.keyE = inputState.keyQ = inputState.keyShift = false;
                    inputState.keyI = inputState.keyK = inputState.keyJ = inputState.keyL = false;
                    inputState.keyUp = inputState.keyDown = inputState.keyLeft =
                        inputState.keyRight = false;
                    inputState.keySpace = false;
                    inputState.mouseLeftDown = false;
                    break;
                case rhi::platform::InputEventType::KeyDown:
                case rhi::platform::InputEventType::KeyUp: {
                    const bool down = (ev.type == rhi::platform::InputEventType::KeyDown);
                    if (ev.keyCode == kKeyW || ev.keyCode == 'w') inputState.keyW = down;
                    else if (ev.keyCode == kKeyS || ev.keyCode == 's') inputState.keyS = down;
                    else if (ev.keyCode == kKeyA || ev.keyCode == 'a') inputState.keyA = down;
                    else if (ev.keyCode == kKeyD || ev.keyCode == 'd') inputState.keyD = down;
                    else if (ev.keyCode == kKeyE || ev.keyCode == 'e') inputState.keyE = down;
                    else if (ev.keyCode == kKeyQ || ev.keyCode == 'q') inputState.keyQ = down;
                    else if (ev.keyCode == kKeyI || ev.keyCode == 'i') inputState.keyI = down;
                    else if (ev.keyCode == kKeyK || ev.keyCode == 'k') inputState.keyK = down;
                    else if (ev.keyCode == kKeyJ || ev.keyCode == 'j') inputState.keyJ = down;
                    else if (ev.keyCode == kKeyL || ev.keyCode == 'l') inputState.keyL = down;
                    else if (ev.keyCode == kKeyUp) inputState.keyUp = down;
                    else if (ev.keyCode == kKeyDown) inputState.keyDown = down;
                    else if (ev.keyCode == kKeyLeft) inputState.keyLeft = down;
                    else if (ev.keyCode == kKeyRight) inputState.keyRight = down;
                    else if (ev.keyCode == kKeySpace) {
                        if (down && !inputState.keySpace) gameplayInput_.jumpPressed = true;
                        inputState.keySpace = down;
                    } else if (ev.keyCode == kKeyShift || ev.keyCode == kKeyRShift) {
                        inputState.keyShift = down;
                    } else if (down && !ev.isRepeat) {
                        if (ev.keyCode == kKeyEscape && hasRealWindow_) {
                            quitRequested_ = true;
                        } else if (ev.keyCode == kKeyTab) {
                            SetUiVisible(!uiVisible_);
                        } else {
                            const bool ctrlHeld =
                                (ev.modifiers & rhi::platform::InputMod_Ctrl) != 0u;
                            if (!editor_.IsEnabled() ||
                                !editor_.HandleKeyDown(ev.keyCode, ctrlHeld, world_, bridge_,
                                                       *sceneRenderer_, assets_, &debugUi_)) {
                                OnKeyDown(ev.keyCode);
                            }
                        }
                    }
                    break;
                }
                case rhi::platform::InputEventType::MouseMove:
                    inputState.mouseLogicalX = ev.x;
                    inputState.mouseLogicalY = ev.y;
                    break;
                case rhi::platform::InputEventType::MouseButtonDown:
                    inputState.mouseLogicalX = ev.x;
                    inputState.mouseLogicalY = ev.y;
                    if (ev.keyCode == 0u) {
                        if (!inputState.mouseLeftDown) inputState.mouseLeftPressed = true;
                        inputState.mouseLeftDown = true;
                    }
                    break;
                case rhi::platform::InputEventType::MouseButtonUp:
                    inputState.mouseLogicalX = ev.x;
                    inputState.mouseLogicalY = ev.y;
                    if (ev.keyCode == 0u) {
                        if (inputState.mouseLeftDown) inputState.mouseLeftReleased = true;
                        inputState.mouseLeftDown = false;
                    }
                    break;
                case rhi::platform::InputEventType::MouseRawDelta:
                    camInput.rawMouseDx += ev.x;
                    camInput.rawMouseDy += ev.y;
                    break;
                case rhi::platform::InputEventType::MouseWheel:
                    inputState.wheelDeltaY += ev.y;
                    break;
                default:
                    break;
            }
        }
        if (quitRequested_) break;

        gameplayInput_.wasdForward =
            (inputState.keyW ? 1.0f : 0.0f) - (inputState.keyS ? 1.0f : 0.0f);
        gameplayInput_.wasdRight =
            (inputState.keyD ? 1.0f : 0.0f) - (inputState.keyA ? 1.0f : 0.0f);
        gameplayInput_.zoomDelta = inputState.wheelDeltaY;
        bool stickSprint = false;
        if (isAndroidNative) {
            const auto stick = rhi::platform::AndroidNativeBridge::Instance().GetVirtualStick();
            if (stick.active) {
                if (std::fabs(stick.axisY) > 0.12f) gameplayInput_.wasdForward = stick.axisY;
                if (std::fabs(stick.axisX) > 0.12f) gameplayInput_.wasdRight = stick.axisX;
                const float mag = std::sqrt(stick.axisX * stick.axisX + stick.axisY * stick.axisY);
                if (mag > 0.85f) stickSprint = true;
            }
        }
        gameplayInput_.altForward =
            ((inputState.keyI || inputState.keyUp) ? 1.0f : 0.0f) -
            ((inputState.keyK || inputState.keyDown) ? 1.0f : 0.0f);
        gameplayInput_.altRight =
            ((inputState.keyL || inputState.keyRight) ? 1.0f : 0.0f) -
            ((inputState.keyJ || inputState.keyLeft) ? 1.0f : 0.0f);
        gameplayInput_.sprint = inputState.keyShift || stickSprint;
        gameplayInput_.jumpDown = inputState.keySpace;

        if (freeCamKeyboardEnabled_) {
            camInput.moveForward = gameplayInput_.wasdForward;
            camInput.moveRight = gameplayInput_.wasdRight;
            camInput.moveUp = (inputState.keyE ? 1.0f : 0.0f) - (inputState.keyQ ? 1.0f : 0.0f);
            camInput.sprint = gameplayInput_.sprint;
        }

        // Feed latest async M23 FFT Ocean height-field readback into PhysicsWorld (zero WaitIdle!)
        if (config_.enablePhysics && config_.enableOceanBuoyancyReadback) {
            renderer::OceanHeightFieldSnapshot oceanSnap{};
            if (sceneRenderer_->GetLatestOceanHeightField(oceanSnap) &&
                oceanSnap.generation != lastOceanFieldGen_) {
                physics_.SetOceanHeightField(
                    oceanSnap.heights.data(), renderer::OceanHeightFieldSnapshot::kGridRes,
                    oceanSnap.patchSizeL1, oceanSnap.waterLevel, oceanSnap.patchSizeL2,
                    oceanSnap.dispX.data(), oceanSnap.dispZ.data(), oceanSnap.generation,
                    oceanSnap.oceanTimeSec);
                lastOceanFieldGen_ = oceanSnap.generation;
            }
        }

        // Interactive 2D Inspector / Built-in E3+E4 3D Scene Editor / E12 Flex SDF UI / E13 Immersive Fold
        hudCollapse_.Update(dtSeconds);
        const bool immersiveClean = hudCollapse_.IsImmersive();
        sceneRenderer_->SetSuppressDefaultHudPanel(immersiveClean);

        bool uiCapturesMouse = false;
        if (uiVisible_) {
            const float dpi = std::max(0.5f, host_->GetDpiScale());
            renderer::ui::UiInputState uiIn{};
            uiIn.mouseX = inputState.mouseLogicalX * dpi;
            uiIn.mouseY = inputState.mouseLogicalY * dpi;
            uiIn.mouseDown = inputState.mouseLeftDown;
            uiIn.mousePressed = inputState.mouseLeftPressed;
            uiIn.mouseReleased = inputState.mouseLeftReleased;
            uiIn.wheelDeltaY = inputState.wheelDeltaY;
            uiIn.fbWidth = curExtent.width;
            uiIn.fbHeight = curExtent.height;
            uiIn.dtSeconds = dtSeconds;
            combinedOverlayVerts_.clear();
            if (!immersiveClean) {
                debugUi_.BeginFrame(uiIn);
                if (editor_.IsEnabled()) {
                    uiCapturesMouse = editor_.UpdateAndBuildOverlay(
                        world_, bridge_, *sceneRenderer_, assets_, vfs_, debugUi_, uiIn,
                        lastBridgeStats_, combinedOverlayVerts_,
                        config_.enablePhysics ? &physics_ : nullptr,
                        config_.enableAudio ? &audio_ : nullptr, &scripts_, &ai_);
                    if (editor_.IsInPlayMode()) {
                        OnBuildPlayHud(world_, debugUi_, *sceneRenderer_, lastBridgeStats_);
                        uiCapturesMouse = uiCapturesMouse || debugUi_.WantsCaptureMouse();
                    }
                } else {
                    OnBuildUi(world_, debugUi_, *sceneRenderer_, lastBridgeStats_);
                    uiCapturesMouse = debugUi_.WantsCaptureMouse();
                }
                debugUi_.EndFrame();
                const auto& uiVerts = debugUi_.GetVertices();
                combinedOverlayVerts_.insert(combinedOverlayVerts_.end(), uiVerts.begin(),
                                             uiVerts.end());
            }

            // E12/E13: Evaluate Flex Elastic Game UI + TrueType SDF vector text (or clean restore pill in Immersive mode)
            ui::UiPointerState flexPtr{};
            flexPtr.x = uiIn.mouseX;
            flexPtr.y = uiIn.mouseY;
            flexPtr.down = uiIn.mouseDown;
            flexPtr.justPressed = uiIn.mousePressed;
            flexPtr.justReleased = uiIn.mouseReleased;
            if (OnBuildFlexUi(world_, sdfFont_, static_cast<float>(curExtent.width),
                              static_cast<float>(curExtent.height), flexPtr,
                              combinedOverlayVerts_)) {
                uiCapturesMouse = true;
            }
            if (sdfFont_.IsDirty()) {
                sceneRenderer_->UpdateSdfFontAtlas(sdfFont_.GetAtlasSize(),
                                                   sdfFont_.GetAtlasSize(),
                                                   sdfFont_.GetPixels());
                sdfFont_.ClearDirty();
            }

            // Draw translucent bottom-left virtual movement thumbstick guide on Android touchscreen
            if (isAndroidNative && !immersiveClean) {
                const auto stick = rhi::platform::AndroidNativeBridge::Instance().GetVirtualStick();
                const float baseCx = stick.active ? stick.originX : 112.0f;
                const float baseCy =
                    stick.active ? stick.originY : (static_cast<float>(curExtent.height) - 118.0f);
                const float knobCx = stick.active ? stick.knobX : baseCx;
                const float knobCy = stick.active ? stick.knobY : baseCy;
                const float rad = stick.active ? stick.radius : 68.0f;
                // Solid-white pixel cell in DebugHudPass 128x64 font atlas (col=0, row=6)
                constexpr float kSolidU0 = 2.0f / 128.0f;
                constexpr float kSolidU1 = 6.0f / 128.0f;
                constexpr float kSolidV0 = (6.0f * 8.0f + 2.0f) / 64.0f;
                constexpr float kSolidV1 = (6.0f * 8.0f + 6.0f) / 64.0f;
                auto pushQuad = [&](float x0, float y0, float x1, float y1, float rC, float gC,
                                    float bC, float aC) {
                    const renderer::passes::HudVertex v0{x0, y0, kSolidU0, kSolidV0, rC, gC, bC, aC};
                    const renderer::passes::HudVertex v1{x1, y0, kSolidU1, kSolidV0, rC, gC, bC, aC};
                    const renderer::passes::HudVertex v2{x1, y1, kSolidU1, kSolidV1, rC, gC, bC, aC};
                    const renderer::passes::HudVertex v3{x0, y1, kSolidU0, kSolidV1, rC, gC, bC, aC};
                    combinedOverlayVerts_.push_back(v0);
                    combinedOverlayVerts_.push_back(v1);
                    combinedOverlayVerts_.push_back(v2);
                    combinedOverlayVerts_.push_back(v0);
                    combinedOverlayVerts_.push_back(v2);
                    combinedOverlayVerts_.push_back(v3);
                };
                // Outer translucent pad + 20-dot ring + golden thumb knob
                pushQuad(baseCx - rad, baseCy - rad, baseCx + rad, baseCy + rad, 0.04f, 0.08f,
                         0.14f, stick.active ? 0.32f : 0.18f);
                constexpr int kSegs = 20;
                for (int s = 0; s < kSegs; ++s) {
                    const float a0 = static_cast<float>(s) * (6.2831853f / kSegs);
                    const float px = baseCx + std::cos(a0) * rad;
                    const float py = baseCy + std::sin(a0) * rad;
                    pushQuad(px - 3.5f, py - 3.5f, px + 3.5f, py + 3.5f, 0.25f, 0.88f, 0.96f,
                             stick.active ? 0.90f : 0.52f);
                }
                pushQuad(knobCx - 20.0f, knobCy - 20.0f, knobCx + 20.0f, knobCy + 20.0f, 0.98f,
                         0.84f, 0.34f, stick.active ? 0.92f : 0.60f);
            }

            sceneRenderer_->SetCustomOverlayVertices(combinedOverlayVerts_);
        } else {
            sceneRenderer_->SetCustomOverlayVertices({});
        }

        // E7 + E16: Sub-second C++ .so gameplay hot-reload & zero-compile XTScript .xts hot-reload
        if (config_.enableGameplayHotReload && !config_.gameplayModulePath.empty()) {
            (void)scripts_.PollAndReload(dtSeconds, world_, &audio_, &debugUi_);
        }
        if (config_.enableAssetHotReload) {
            (void)xtScript_.PollHotReloads(dtSeconds, vfs_);
        }

        // Fixed-timestep simulation ticks (paused in Editor Edit mode; live in PIE Play mode!)
        const uint32_t fixedSteps = clock_.Advance(static_cast<double>(dtSeconds));
        const float fixedDt = clock_.GetFixedStepF();
        const bool runSimTicks = !editor_.IsEnabled() || editor_.IsInPlayMode();
        if (runSimTicks) {
            for (uint32_t s = 0; s < fixedSteps; ++s) {
                world_.SnapshotPreviousTransforms();
                OnFixedUpdate(world_, fixedDt);
                scripts_.FixedUpdate(world_, fixedDt, &audio_, &debugUi_);
                ai_.Update(world_, physics_, fixedDt, &jobs_);
                if (config_.enablePhysics) {
                    physics_.Step(world_, fixedDt);
                }
                animSystem_.Update(world_, fixedDt, config_.enablePhysics ? &physics_ : nullptr,
                                   &events_);
                events_.Flush();
                (void)world_.UpdateTransformHierarchy();
                if (config_.enablePhysics) {
                    cloth_.Step(world_, fixedDt, &jobs_);
                }
                if (netSession_.IsActive()) {
                    netSession_.Update(world_, static_cast<double>(fixedDt));
                }
            }
        } else {
            for (uint32_t s = 0; s < fixedSteps; ++s) {
                world_.SnapshotPreviousTransforms();
                events_.Flush();
                (void)world_.UpdateTransformHierarchy();
            }
            if (config_.enablePhysics) {
                physics_.SyncBroadphase(world_);
            }
        }

        // Variable-timestep presentation update (camera / orbit / demo logic)
        if (!uiCapturesMouse &&
            (camInput.moveForward != 0.0f || camInput.moveRight != 0.0f ||
             camInput.moveUp != 0.0f ||
             (inputState.mouseLeftDown &&
              (camInput.rawMouseDx != 0.0f || camInput.rawMouseDy != 0.0f)))) {
            renderer::scene::CameraInputState applied = camInput;
            if (!inputState.mouseLeftDown) {
                applied.rawMouseDx = 0.0f;
                applied.rawMouseDy = 0.0f;
            }
            sceneRenderer_->UpdateCamera(applied, dtSeconds);
        }
        OnUpdate(world_, dtSeconds, camInput, uiCapturesMouse);
        if (runSimTicks) {
            scripts_.Update(world_, dtSeconds, &audio_, &debugUi_);
        }

        // E6: Sync 3D Audio Listener (camera/ECS) and all AudioSourceComponent entities
        // (Keep live 3D audio audible in both Editor viewport & PIE Play mode; user can toggle M to mute)
        if (config_.enableAudio && audio_.IsInitialized()) {
            const auto cp = sceneRenderer_->GetCamera().GetPosition();
            const auto cf = sceneRenderer_->GetCamera().GetForwardDir();
            const auto cu = sceneRenderer_->GetCamera().GetUpDir();
            audio_.SyncWorld(world_, {cp.x, cp.y, cp.z}, {cf.x, cf.y, cf.z}, {cu.x, cu.y, cu.z},
                             dtSeconds, true);
        }

        // Handle dropped asset files (e.g. .glb / .gltf hot-stream into ECS World)
        if (textSvc_) {
            const auto dropped = textSvc_->GetDroppedFiles();
            if (!dropped.empty()) {
                OnFilesDropped(std::vector<std::string>(dropped.begin(), dropped.end()));
            }
        }

        // E15: Non-blocking Open-World 2D Grid WorldPartition streaming (< 1.5ms budget, zero WaitIdle)
        if (config_.enableWorldPartition && worldPartition_.GetCellCount() > 0u) {
            const auto cp = sceneRenderer_->GetCamera().GetPosition();
            worldPartition_.Update(world_, vfs_, jobs_, {cp.x, cp.y, cp.z}, &assets_,
                                   sceneRenderer_.get());
        }

        // Poll FileWatcher hot-reloads & pump frame-budgeted async GPU asset uploads (ENG-C-06)
        (void)assets_.PollHotReloads(dtSeconds);
        (void)assets_.PumpMainThreadUploads(sceneRenderer_.get(), config_.assetUploadBudgetMs);

        // Sync E10 CDLOD Island Terrain & shared exact HeightField collider (zero WaitIdle)
        terrain_.SyncWorld(world_, config_.enablePhysics ? &physics_ : nullptr,
                           sceneRenderer_.get());

        // E17: Sync XPBD wind-driven cloth dynamic meshes to SceneRenderer (zero WaitIdle)
        cloth_.SyncToRenderer(world_, sceneRenderer_.get());

        // Zero-WaitIdle incremental ECS World -> SceneRenderer synchronization
        lastBridgeStats_ = bridge_.Sync(world_, static_cast<float>(clock_.GetInterpAlpha()),
                                        *sceneRenderer_, config_.syncEcsPrimaryCamera, &assets_,
                                        &particles_, runSimTicks ? dtSeconds : 0.0f);

        // Render frame
        r = sceneRenderer_->RenderFrame(frameIndex_, dtSeconds);
        if (!r.ok()) {
            if (isAndroidNative &&
                (r.code == rhi::ErrorCode::SwapChainOutOfDate || !host_->IsSurfaceAvailable())) {
                if (swapChain_.IsValid()) {
                    sceneRenderer_->DrainInFlightFrames();
                    (void)device_->Destroy(swapChain_);
                    swapChain_ = {};
                    sceneRenderer_->SetSwapChain({});
                }
                continue;
            }
            std::cerr << "[XTEngine] RenderFrame failed at frame " << frameIndex_ << ": "
                      << r.message << "\n";
            ShutdownAll();
            return 1;
        }
        const float frameElapsedMs =
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - frameStart)
                .count();
        framePacer_.RecordFrameDurationMs(frameElapsedMs);
        framePacer_.PaceEndOfFrame(frameStart,
                                   hasRealWindow_ && !isAndroidNative && config_.targetRefreshHz > 0u);
        ++frameIndex_;
    }

    const auto stats = sceneRenderer_->GetLastFrameStats();
    const auto aStats = assets_.GetStats();
    std::cout << "[XTEngine] Completed " << frameIndex_ << " frames | Entities="
              << world_.GetAliveEntityCount() << " | ActiveRenderSlots="
              << lastBridgeStats_.activeMeshInstances << "/" << lastBridgeStats_.poolCapacity
              << " | StreamedMeshes=" << sceneRenderer_->GetStreamedMeshCount()
              << " (Ready=" << aStats.readyCount << "/" << aStats.totalRegistered << ")"
              << " | Lights=" << lastBridgeStats_.activeLights
              << " | GPU=" << stats.gpuTotalMs << " ms\n";

    ShutdownAll();
    return 0;
}

}  // namespace engine::runtime
