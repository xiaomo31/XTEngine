#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "engine/rhi/core/rhi.h"
#include "engine/rhi/platform/android_window_host.h"
#include "engine/rhi/platform/platform.h"
#include "test_framework.h"

using namespace rhi;
using namespace rhi::platform;

namespace {

// ============================================================================
// T-02, T-04, C-02, C-03, C-10, C-11 & C-12: 窗口模式、HiDPI、最小化恢复与独占全屏降级
// ============================================================================
void TestWindowModesHiDpiAndMinimize_T02_T04_C11() {
    // 0x0 窗口创建必须拒绝 (InvalidArgument)
    {
        WindowDesc bad{};
        bad.width = 0;
        bad.height = 720;
        bad.mode = WindowMode::Windowed;
        std::unique_ptr<WindowHost> out;
        RHI_EXPECT_ERR(CreateWindowHost(bad, out), ErrorCode::InvalidArgument);
    }

    // 图标像素在 CreateWindowHost 返回前深拷贝，调用方可立即释放输入缓冲；C-12 无边框装饰标志校验
    std::vector<uint8_t> tempIcon(16 * 16 * 4, 0xAB);
    WindowDesc desc{};
    desc.width = 1280;
    desc.height = 720;
    desc.title = "RHI Platform Contract Window";
    desc.headlessMaxFrames = 10;
    desc.iconRgba8 = tempIcon.data();
    desc.iconWidth = 16;
    desc.iconHeight = 16;
    desc.decorated = false;
    desc.allowHighDpi = true;
    desc.initialDpiScale = 2.0f;

    std::unique_ptr<WindowHost> host;
    RHI_EXPECT_OK(CreateWindowHost(desc, host));
    tempIcon.clear();
    tempIcon.shrink_to_fit();

    RHI_EXPECT(host != nullptr);
    RHI_EXPECT(!host->GetStateFlags().decorated);

    // T-04 / C-02: 200% HiDPI 下物理帧缓冲尺寸 == 2 * 逻辑尺寸
    RHI_EXPECT_EQ(host->GetLogicalSize(), (Extent2D{1280, 720}));
    RHI_EXPECT_EQ(host->GetFramebufferSize(), (Extent2D{2560, 1440}));
    RHI_EXPECT(std::fabs(host->GetDpiScale() - 2.0f) < 1e-4f);

    // T-02 / C-03: 最小化返回 {0,0}，恢复后返回真实物理尺寸并置位 ConsumeResized
    host->SimulateMinimize(true);
    RHI_EXPECT(host->GetStateFlags().minimized);
    RHI_EXPECT_EQ(host->GetFramebufferSize(), (Extent2D{0, 0}));
    RHI_EXPECT_EQ(host->GetLogicalSize(), (Extent2D{0, 0}));
    RHI_EXPECT(host->ConsumeResized());
    RHI_EXPECT(!host->ConsumeResized());

    host->SimulateMinimize(false);
    RHI_EXPECT(!host->GetStateFlags().minimized);
    RHI_EXPECT(host->ConsumeResized());
    RHI_EXPECT_EQ(host->GetFramebufferSize(), (Extent2D{2560, 1440}));

    // C-11: 合成器拒绝 ExclusiveFullscreen 时安全自动降级至 BorderlessFullscreen
    host->SetExclusiveFullscreenSupported(false);
    RHI_EXPECT_OK(host->SetWindowMode(WindowMode::ExclusiveFullscreen, 0));
    RHI_EXPECT_EQ(host->GetWindowMode(), WindowMode::BorderlessFullscreen);
    RHI_EXPECT(host->ConsumeResized());

    // 允许 ExclusiveFullscreen 时可正常进入独占全屏并切回窗口态恢复原逻辑尺寸
    host->SetExclusiveFullscreenSupported(true);
    RHI_EXPECT_OK(host->SetWindowMode(WindowMode::ExclusiveFullscreen, 1));
    RHI_EXPECT_EQ(host->GetWindowMode(), WindowMode::ExclusiveFullscreen);
    RHI_EXPECT_EQ(host->GetDisplayIndex(), 1u);

    RHI_EXPECT_OK(host->SetWindowMode(WindowMode::Windowed, 0));
    RHI_EXPECT_EQ(host->GetWindowMode(), WindowMode::Windowed);
    RHI_EXPECT_EQ(host->GetLogicalSize(), (Extent2D{1280, 720}));
}

// ============================================================================
// T-08 & 4.1: DisplayManager 两段式显示器枚举、毫赫兹刷新率、HDR 校验与热拔出回退
// ============================================================================
void TestDisplayManagerAndHotplug_T08() {
    std::unique_ptr<DisplayManager> dm;
    RHI_EXPECT_OK(CreateDisplayManager(dm));

    uint32_t dispCount = 0;
    RHI_EXPECT_ERR(dm->EnumerateDisplays({}, nullptr), ErrorCode::InvalidArgument);
    RHI_EXPECT_OK(dm->EnumerateDisplays({}, &dispCount));
    RHI_EXPECT(dispCount >= 2u);

    std::vector<DisplayInfo> displays(dispCount);
    RHI_EXPECT_OK(dm->EnumerateDisplays(displays, &dispCount));
    RHI_EXPECT(displays[0].isPrimary);
    RHI_EXPECT(!displays[0].hdrSupported);
    RHI_EXPECT(displays[1].hdrSupported);
    RHI_EXPECT(std::fabs(displays[1].dpiScale - 2.0f) < 1e-4f);

    // 毫赫兹整数精确区分 59.94Hz (59940) 与 60Hz (60000)
    uint32_t modeCount = 0;
    RHI_EXPECT_OK(dm->EnumerateDisplayModes(0, {}, &modeCount));
    RHI_EXPECT(modeCount >= 3u);
    std::vector<DisplayModeInfo> modes(modeCount);
    RHI_EXPECT_OK(dm->EnumerateDisplayModes(0, modes, &modeCount));
    bool saw5994 = false;
    bool saw6000 = false;
    for (const auto& m : modes) {
        if (m.refreshRateMhz == 59940) saw5994 = true;
        if (m.refreshRateMhz == 60000) saw6000 = true;
    }
    RHI_EXPECT(saw5994 && saw6000);

    std::unique_ptr<WindowHost> host;
    RHI_EXPECT_OK(CreateWindowHost({}, host));

    // Windowed 下调用 SetExclusiveDisplayMode 必须返回 Unsupported
    DisplayModeInfo hdrMode{2560, 1440, 120000, ColorSpace::Hdr10St2084};
    RHI_EXPECT_ERR(dm->SetExclusiveDisplayMode(*host, hdrMode), ErrorCode::Unsupported);

    // 切换至副屏 ExclusiveFullscreen 后开启 HDR 模式成功
    RHI_EXPECT_OK(host->SetWindowMode(WindowMode::ExclusiveFullscreen, 1));
    RHI_EXPECT_OK(dm->SetExclusiveDisplayMode(*host, hdrMode));
    RHI_EXPECT(host->GetStateFlags().hdrActive);

    // 模拟副屏热拔出：自动回退至主屏 Windowed 并关闭失效 HDR 状态
    dm->SimulateDisplayDisconnect(1, host.get());
    RHI_EXPECT_EQ(host->GetDisplayIndex(), 0u);
    RHI_EXPECT_EQ(host->GetWindowMode(), WindowMode::Windowed);
    RHI_EXPECT(!host->GetStateFlags().hdrActive);
}

// ============================================================================
// T-05, C-05, C-06 & C-07: InputController 原始鼠标纯粹性、单调时间戳、失焦解锁与手柄隔离
// ============================================================================
void TestInputRawMouseFocusUnlockAndGamepad_T05() {
    std::unique_ptr<WindowHost> host;
    RHI_EXPECT_OK(CreateWindowHost({}, host));

    // 作用域测试 InputController RAII 退出自动解锁 (5.7)
    {
        std::unique_ptr<InputController> input;
        RHI_EXPECT_OK(CreateInputController(input));
        input->AttachWindow(*host);

        // C-05: 硬件不支持 Raw Input 时显式返回 Unsupported，不伪造
        input->SetRawMouseHardwareSupported(false);
        RHI_EXPECT_ERR(input->SetRawMouseInput(*host, true), ErrorCode::Unsupported);
        RHI_EXPECT(!input->IsRawMouseInputActive(*host));

        // 开启硬件支持并设定 3.0x 系统 UI 加速曲线：验证 MouseRawDelta 不受加速影响
        input->SetRawMouseHardwareSupported(true);
        input->SetOsCursorAccelerationScale(3.0f);
        RHI_EXPECT_OK(input->SetRawMouseInput(*host, true));
        RHI_EXPECT(input->IsRawMouseInputActive(*host));

        input->InjectRawMouseSample(*host, 12.0f, -5.0f, 1000);
        // C-07: 注入乱序时间戳 (900 < 1000)，内部保证单调非降 (>= 1000)
        InputEvent keyEv{};
        keyEv.type = InputEventType::KeyDown;
        keyEv.keyCode = 87;  // 'W'
        keyEv.timestampNs = 900;
        input->InjectEvent(*host, keyEv);

        host->PollEvents();
        auto evs = input->GetEvents();
        RHI_EXPECT_EQ(evs.size(), 3u);
        RHI_EXPECT_EQ(evs[0].type, InputEventType::MouseMove);
        RHI_EXPECT(std::fabs(evs[0].x - 36.0f) < 1e-4f);  // UI 坐标受 3x 加速
        RHI_EXPECT_EQ(evs[1].type, InputEventType::MouseRawDelta);
        RHI_EXPECT(std::fabs(evs[1].x - 12.0f) < 1e-4f);  // RawDelta 保持未加速原始值
        RHI_EXPECT(std::fabs(evs[1].y - (-5.0f)) < 1e-4f);
        RHI_EXPECT(evs[1].timestampNs >= evs[0].timestampNs);
        RHI_EXPECT(evs[2].timestampNs >= evs[1].timestampNs);

        // C-06 / T-05: 锁定指针后模拟 Alt+Tab 失焦 -> 立即释放 PointerLock 并恢复光标可见
        RHI_EXPECT_OK(input->SetPointerLock(*host, true));
        RHI_EXPECT(input->IsPointerLocked(*host));
        RHI_EXPECT(!input->IsCursorVisible(*host));

        host->SimulateFocus(false);
        RHI_EXPECT(!input->IsPointerLocked(*host));
        RHI_EXPECT(input->IsCursorVisible(*host));
        RHI_EXPECT(!host->GetStateFlags().pointerLocked);

        // 失焦状态下禁止强行重锁指针
        RHI_EXPECT_ERR(input->SetPointerLock(*host, true), ErrorCode::InvalidState);

        // 重新获焦并加锁，随后走出作用域验证 ~InputController RAII 自动解锁
        host->SimulateFocus(true);
        RHI_EXPECT_OK(input->SetPointerLock(*host, true));
        RHI_EXPECT(host->GetStateFlags().pointerLocked);
    }
    RHI_EXPECT(!host->GetStateFlags().pointerLocked);
    RHI_EXPECT(!host->GetStateFlags().rawMouseActive);

    // 独立手柄子系统与失焦静音策略 (Q-08)
    std::unique_ptr<GamepadSubsystem> padSys;
    RHI_EXPECT_OK(CreateGamepadSubsystem(padSys));
    GamepadState sim{};
    sim.connected = true;
    sim.buttonsMask = 0x5u;
    sim.leftStickX = 0.75f;
    padSys->SimulateGamepadState(0, sim);

    GamepadState polled{};
    RHI_EXPECT(padSys->PollGamepad(0, false, polled));
    RHI_EXPECT(polled.connected);
    RHI_EXPECT_EQ(polled.buttonsMask, 0u);  // 默认失焦屏蔽按键输入

    RHI_EXPECT(padSys->PollGamepad(0, true, polled));
    RHI_EXPECT_EQ(polled.buttonsMask, 0x5u);
    RHI_EXPECT(std::fabs(polled.leftStickX - 0.75f) < 1e-4f);
}

// ============================================================================
// T-06, T-07 & C-08: UTF-8 剪贴板、CJK IME 游戏态隔离与文件拖放帧清理
// ============================================================================
void TestTextClipboardImeAndFileDrop_T06_T07_C08() {
    std::unique_ptr<WindowHost> host;
    RHI_EXPECT_OK(CreateWindowHost({}, host));
    std::unique_ptr<InputController> input;
    RHI_EXPECT_OK(CreateInputController(input));
    std::unique_ptr<TextAndClipboardService> textSvc;
    RHI_EXPECT_OK(CreateTextAndClipboardService(textSvc));

    input->AttachWindow(*host);
    textSvc->AttachWindow(*host, input.get());

    // T-06: UTF-8 剪贴板读写（含中文、日文与 Emoji）
    RHI_EXPECT_ERR(textSvc->SetClipboardText(nullptr), ErrorCode::InvalidArgument);
    const std::string kClip = "引擎剪贴板测试 こんにちは 🚀🎮";
    RHI_EXPECT_OK(textSvc->SetClipboardText(kClip.c_str()));
    std::string gotClip;
    RHI_EXPECT_OK(textSvc->GetClipboardText(gotClip));
    RHI_EXPECT_EQ(gotClip, kClip);

    // C-08: 默认非编辑态下 IME 处于关闭态，不得拦截游戏按键或弹出组合串
    RHI_EXPECT(!textSvc->IsTextInputActive());
    RHI_EXPECT(!textSvc->SimulateImeComposition(*host, "wasd", 4, 0));

    // 自绘文本框获焦：激活 BeginTextInput 并定位候选框矩形
    textSvc->BeginTextInput(*host, {240, 520, 2, 28});
    RHI_EXPECT(textSvc->IsTextInputActive());
    RHI_EXPECT_EQ(textSvc->GetCandidateAnchor().x, 240);
    RHI_EXPECT(textSvc->SimulateImeComposition(*host, "zhongwen", 8, 3));
    ImeCompositionView comp = textSvc->GetCurrentComposition();
    RHI_EXPECT_EQ(std::string(comp.preeditUtf8), "zhongwen");
    RHI_EXPECT_EQ(comp.cursorByteOffset, 8u);
    RHI_EXPECT_EQ(comp.selectionLength, 3u);

    RHI_EXPECT(textSvc->SimulateTextCommit(*host, "中文输入"));
    RHI_EXPECT_EQ(textSvc->GetLastCommittedText(), "中文输入");
    RHI_EXPECT_EQ(std::string(textSvc->GetCurrentComposition().preeditUtf8), "");
    textSvc->EndTextInput(*host);
    RHI_EXPECT(!textSvc->IsTextInputActive());

    // T-07: 拖入含中文与空格路径列表，当帧可读、下一帧 PollEvents 自动清空
    std::array<std::string, 2> rawDrops{{
        "C:\\Mods\\高清材质包 v2\\albedo map.png",
        "/home/user/资源 目录/scene config.json",
    }};
    textSvc->SimulateFileDrop(*host, rawDrops);
    host->PollEvents();

    auto dropped = textSvc->GetDroppedFiles();
    RHI_EXPECT_EQ(dropped.size(), 2u);
    RHI_EXPECT_EQ(dropped[0], "C:/Mods/高清材质包 v2/albedo map.png");
    RHI_EXPECT_EQ(dropped[1], "/home/user/资源 目录/scene config.json");

    bool sawIme = false, sawText = false, sawDrop = false;
    for (const auto& ev : input->GetEvents()) {
        if (ev.type == InputEventType::ImeComposition) sawIme = true;
        if (ev.type == InputEventType::TextInput) sawText = true;
        if (ev.type == InputEventType::FileDrop) sawDrop = true;
    }
    RHI_EXPECT(sawIme && sawText && sawDrop);

    // 下一帧 PollEvents 后拖放列表自动清空
    host->PollEvents();
    RHI_EXPECT(textSvc->GetDroppedFiles().empty());
}

// ============================================================================
// T-03, T-08 & C-09: 电源抑制 RAII 归零与 WSI 非法实例扩展契约校验
// ============================================================================
void TestPowerPolicyRaiiAndWsiExtensionCheck_T03_T08() {
    std::unique_ptr<WindowHost> host;
    RHI_EXPECT_OK(CreateWindowHost({}, host));

    RHI_EXPECT_EQ(PlatformPowerAndPresent::GetGlobalInhibitCount(), 0u);
    {
        std::unique_ptr<PlatformPowerAndPresent> power;
        RHI_EXPECT_OK(CreatePlatformPowerAndPresent(power));
        PowerAndDisplayPolicy pol{};
        pol.preventScreensaver = true;
        pol.preventSystemSleep = true;
        pol.preferDirectDisplay = true;
        RHI_EXPECT_OK(power->ApplyPowerPolicy(pol));
        RHI_EXPECT_EQ(PlatformPowerAndPresent::GetGlobalInhibitCount(), 1u);
        // Headless 下并非 DRM/KMS 原生直出，必须如实反映 false
        RHI_EXPECT(!power->IsDirectScanoutActive(*host));
    }
    // C-09 / T-08: 离开作用域析构后防休眠抑制计数自动恢复归零
    RHI_EXPECT_EQ(PlatformPowerAndPresent::GetGlobalInhibitCount(), 0u);

    // T-03: 请求不存在的 Vulkan WSI 实例扩展必须返回 Unsupported
    const char* badExt = "VK_EXT_nonexistent_fake_wsi_surface_999";
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.enablePresentation = true;
    dd.requiredInstanceExtensions = std::span<const char* const>(&badExt, 1);
    RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::Unsupported);
}

// ============================================================================
// Android 原生窗口桥接与 VK_KHR_android_surface 生命周期/虚拟摇杆契约校验
// ============================================================================
void TestAndroidNativeBridgeAndWsiContract() {
    auto& br = AndroidNativeBridge::Instance();
    br.Reset();
    RHI_EXPECT(br.GetCurrentWindow() == nullptr);
    RHI_EXPECT(!br.IsDestroyRequested());
    RHI_EXPECT(!br.IsPaused());

    br.SetPaths("/data/user/0/com.xtengine.harbor/files",
                "/data/app/com.xtengine.harbor/lib/arm64", nullptr);
    RHI_EXPECT_EQ(br.GetInternalDataPath(), "/data/user/0/com.xtengine.harbor/files");
    RHI_EXPECT_EQ(br.GetNativeLibDir(), "/data/app/com.xtengine.harbor/lib/arm64");

    int dummyWin1 = 1;
    int dummyWin2 = 2;
    br.OnNativeWindowCreated(&dummyWin1);
    RHI_EXPECT(br.GetCurrentWindow() == &dummyWin1);
    RHI_EXPECT(!br.ConsumeWindowRecreated());  // 首次窗口创建不视为重建

    br.OnNativeWindowResized(&dummyWin1);
    RHI_EXPECT(br.ConsumeWindowResized());
    RHI_EXPECT(!br.ConsumeWindowResized());

    // 模拟切后台销毁再恢复创建：必须置位 ConsumeWindowRecreated 触发 SwapChain 重建
    br.OnAppPause();
    RHI_EXPECT(br.IsPaused());
    br.OnNativeWindowDestroyed(&dummyWin1);
    RHI_EXPECT(br.GetCurrentWindow() == nullptr);

    br.OnAppResume();
    RHI_EXPECT(!br.IsPaused());
    br.OnNativeWindowCreated(&dummyWin2);
    RHI_EXPECT(br.GetCurrentWindow() == &dummyWin2);
    RHI_EXPECT(br.ConsumeWindowRecreated());
    RHI_EXPECT(!br.ConsumeWindowRecreated());

    // 多点触控虚拟摇杆状态线程安全读写
    VirtualTouchStickState st{};
    st.active = true;
    st.axisX = -0.65f;
    st.axisY = 0.90f;
    st.originX = 120.0f;
    st.originY = 600.0f;
    st.knobX = 72.0f;
    st.knobY = 533.0f;
    br.SetVirtualStick(st);
    const auto got = br.GetVirtualStick();
    RHI_EXPECT(got.active);
    RHI_EXPECT(std::fabs(got.axisX - (-0.65f)) < 1e-4f);
    RHI_EXPECT(std::fabs(got.axisY - 0.90f) < 1e-4f);

    // Android 原生 WSI 契约：Null 后端返回 Unsupported；Vulkan 后端传入空窗口句柄返回 InvalidArgument
    std::unique_ptr<Device> nullDev;
    DeviceDesc nd{};
    nd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(nd, nullDev));
    void* surf = nullptr;
    NativeWindowDesc badAndroid{NativeWindowSystem::Android, nullptr, nullptr};
    RHI_EXPECT_ERR(CreateVulkanSurfaceFromNativeWindow(*nullDev, badAndroid, &surf),
                   ErrorCode::Unsupported);

    std::unique_ptr<Device> vkDev;
    DeviceDesc vd{};
    vd.backend = BackendType::Vulkan;
    vd.enablePresentation = true;
    if (CreateDevice(vd, vkDev).ok() && vkDev) {
        RHI_EXPECT_ERR(CreateVulkanSurfaceFromNativeWindow(*vkDev, badAndroid, &surf),
                       ErrorCode::InvalidArgument);
    }

    br.OnAppDestroy();
    RHI_EXPECT(br.IsDestroyRequested());
    br.Reset();
}

}  // namespace

int main() {
    TestWindowModesHiDpiAndMinimize_T02_T04_C11();
    TestDisplayManagerAndHotplug_T08();
    TestInputRawMouseFocusUnlockAndGamepad_T05();
    TestTextClipboardImeAndFileDrop_T06_T07_C08();
    TestPowerPolicyRaiiAndWsiExtensionCheck_T03_T08();
    TestAndroidNativeBridgeAndWsiContract();
    return rhi_test::Summary("Window_Platform_M1_M5");
}
