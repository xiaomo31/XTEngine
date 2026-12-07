#include "engine/rhi/core/rhi.h"
#include "engine/rhi/backends/null/null_backend.h"
#include "test_framework.h"

#include <array>

using namespace rhi;

static void TestAdapterAndDeviceLifecycle_T18_T30() {
    // T-18: EnumerateAdapters 不接受 Auto
    uint32_t count = 0;
    RHI_EXPECT_ERR(EnumerateAdapters(BackendType::Auto, {}, &count), ErrorCode::InvalidArgument);

    // 两段式查询
    RHI_EXPECT_OK(EnumerateAdapters(BackendType::Null, {}, &count));
    RHI_EXPECT(count >= 1);
    std::vector<AdapterInfo> adapters(count);
    RHI_EXPECT_OK(EnumerateAdapters(BackendType::Null, adapters, &count));
    RHI_EXPECT(adapters[0].supportsPresent);

    // T-30: Caps 完整性负例（漏填 shaderLanguage、rayTracing 与 maxRayRecursionDepth 不一致）
    {
        Caps bad = null_backend::MakeDefaultNullCaps();
        bad.shaderLanguage = ShaderLanguage::Unknown;
        null_backend::SetNullCapsOverride(bad);
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::InvalidState);
        RHI_EXPECT(dev == nullptr);

        bad = null_backend::MakeDefaultNullCaps();
        bad.rayTracing = true;
        bad.maxRayRecursionDepth = 0;
        null_backend::SetNullCapsOverride(bad);
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::InvalidState);

        bad = null_backend::MakeDefaultNullCaps();
        bad.bindless = true;
        bad.maxBindingsPerSet = 2;  // 需 >= 4 (Q-109)
        null_backend::SetNullCapsOverride(bad);
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::InvalidState);

        // Q-165: 独立 rayQuery（无 rayTracingPipeline）须依赖 bufferDeviceAddress 且不开启 rayTracingIndirect
        Caps rqOnly = null_backend::MakeDefaultNullCaps();
        rqOnly.rayTracing = false;
        rqOnly.rayTracingIndirect = false;
        rqOnly.maxRayRecursionDepth = 0;
        rqOnly.rayQuery = true;
        rqOnly.rayTracingUpdate = true;
        rqOnly.rayTracingCompaction = true;
        null_backend::SetNullCapsOverride(rqOnly);
        RHI_EXPECT_OK(CreateDevice(dd, dev));
        RHI_EXPECT_OK(dev->Shutdown());
        dev.reset();

        rqOnly.bufferDeviceAddress = false;
        null_backend::SetNullCapsOverride(rqOnly);
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::InvalidState);

        rqOnly.bufferDeviceAddress = true;
        rqOnly.rayTracingIndirect = true;
        null_backend::SetNullCapsOverride(rqOnly);
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::InvalidState);

        null_backend::SetNullCapsOverride(std::nullopt);
    }

    // framesInFlight 校验 & 重复队列校验
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 0;
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::InvalidArgument);

        dd.framesInFlight = 99;
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::Unsupported);

        dd.framesInFlight = 2;
        std::array<QueueType, 2> dupQueues{QueueType::Graphics, QueueType::Graphics};
        dd.requestedQueues = dupQueues;
        RHI_EXPECT_ERR(CreateDevice(dd, dev), ErrorCode::InvalidArgument);
    }

    // 正常创建 + Shutdown 幂等 + 关闭后旧句柄返回 InvalidState
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.framesInFlight = 2;
    RHI_EXPECT_OK(CreateDevice(dd, dev));
    RHI_EXPECT(dev != nullptr);
    DeviceId firstId = dev->GetId();

    Handle<Buffer> buf;
    BufferDesc bd{};
    bd.size = 256;
    bd.usage = BufferUsage::Vertex;
    RHI_EXPECT_OK(dev->CreateBuffer(bd, buf));

    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
    RHI_EXPECT_OK(dev->Shutdown());  // 幂等
    RHI_EXPECT_EQ(dev->GetId(), firstId);
    RHI_EXPECT_ERR(dev->Destroy(buf), ErrorCode::InvalidState);

    // 新建 DeviceId 单调递增，旧句柄交给新 Device 返回 ForeignHandle
    std::unique_ptr<Device> dev2;
    RHI_EXPECT_OK(CreateDevice(dd, dev2));
    RHI_EXPECT(dev2->GetId() > firstId);
    RHI_EXPECT_ERR(dev2->Destroy(buf), ErrorCode::ForeignHandle);
    RHI_EXPECT_OK(dev2->Shutdown());
}

static void TestHandleGenerationAndCommandListStateMachine_T02() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // 无效句柄销毁
    Handle<Buffer> invalid{};
    RHI_EXPECT_ERR(dev->Destroy(invalid), ErrorCode::InvalidHandle);

    // 创建、销毁、double destroy -> StaleHandle、复用代际递增（防 ABA）
    Handle<Buffer> b1;
    BufferDesc bd{};
    bd.size = 128;
    bd.usage = BufferUsage::Vertex;
    RHI_EXPECT_OK(dev->CreateBuffer(bd, b1));
    RHI_EXPECT(b1.IsValid());
    RHI_EXPECT_OK(dev->Destroy(b1));
    RHI_EXPECT_ERR(dev->Destroy(b1), ErrorCode::StaleHandle);

    dev->CollectGarbage();
    Handle<Buffer> b2;
    RHI_EXPECT_OK(dev->CreateBuffer(bd, b2));
    RHI_EXPECT_EQ(b2.index, b1.index);
    RHI_EXPECT(b2.generation >= b1.generation + 2);  // Destroy +1, Reuse +1

    // CommandList 状态机校验（C-10）
    Handle<CommandList> clh;
    CommandListDesc cld{};
    RHI_EXPECT_OK(dev->CreateCommandList(cld, clh));
    CommandList* cl = dev->GetCommandList(clh);
    RHI_EXPECT_EQ(cl->GetState(), CommandListState::Initial);
    RHI_EXPECT_ERR(cl->End(), ErrorCode::InvalidState);  // 未 Begin 就 End
    RHI_EXPECT_OK(cl->Begin());
    RHI_EXPECT_EQ(cl->GetState(), CommandListState::Recording);
    RHI_EXPECT_ERR(cl->Begin(), ErrorCode::InvalidState);  // 重复 Begin
    RHI_EXPECT_OK(cl->End());
    RHI_EXPECT_EQ(cl->GetState(), CommandListState::Executable);
    RHI_EXPECT_ERR(cl->End(), ErrorCode::InvalidState);  // 重复 End

    // T-30 GetFormatInfo 全格式一致性抽检
    FormatInfo d24All = dev->GetFormatInfo(Format::D24UnormS8Uint, TextureAspect::All);
    RHI_EXPECT(d24All.depth && d24All.stencil && d24All.bytesPerBlock == 0);
    FormatInfo d24D = dev->GetFormatInfo(Format::D24UnormS8Uint, TextureAspect::DepthOnly);
    RHI_EXPECT_EQ(d24D.bytesPerBlock, 4u);
    FormatInfo d24S = dev->GetFormatInfo(Format::D24UnormS8Uint, TextureAspect::StencilOnly);
    RHI_EXPECT_EQ(d24S.bytesPerBlock, 1u);
    FormatInfo bc7 = dev->GetFormatInfo(Format::BC7Unorm, TextureAspect::All);
    RHI_EXPECT(bc7.compressed && bc7.bytesPerBlock == 16 && bc7.blockExtent.width == 4);
    FormatInfo rgb32 = dev->GetFormatInfo(Format::RGB32Float, TextureAspect::All);
    RHI_EXPECT_EQ(rgb32.bytesPerBlock, 12u);  // 与 QueryFormatSupport 解耦 (Q-77)

    RHI_EXPECT_OK(dev->Shutdown());
}

int main() {
    TestAdapterAndDeviceLifecycle_T18_T30();
    TestHandleGenerationAndCommandListStateMachine_T02();
    return rhi_test::Summary("M1_Core_Device");
}
