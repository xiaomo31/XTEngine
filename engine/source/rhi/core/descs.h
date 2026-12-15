#pragma once

#include "rhi/core/types.h"

namespace rhi {

// ============================================================================
// 4.2 资源只读快照信息
// ============================================================================
struct BufferInfo {
    uint64_t size = 0;
    BufferUsage usage = BufferUsage::None;
    MemoryType memory = MemoryType::GpuOnly;
    uint32_t structuredStride = 0;
    uint64_t deviceAddress = 0;
};

struct TextureInfo {
    Format format = Format::Undefined;
    TextureType type = TextureType::Texture2D;
    Extent3D extent{};
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    uint32_t sampleCount = 1;
    TextureUsage usage = TextureUsage::None;
};

// ============================================================================
// 4.10 资源与状态描述
// ============================================================================
struct BufferDesc {
    uint64_t size = 0;
    BufferUsage usage = BufferUsage::None;
    MemoryType memory = MemoryType::GpuOnly;
    ResourceState initialState = ResourceState::Undefined;
    SharingMode sharing = SharingMode::Exclusive;
    uint32_t structuredStride = 0;
    const char* debugName = nullptr;
};

struct BufferViewDesc {
    Handle<Buffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;
    Format format = Format::Undefined;
    uint32_t stride = 0;
    const char* debugName = nullptr;
};

struct TextureDesc {
    TextureType type = TextureType::Texture2D;
    Format format = Format::Undefined;
    Extent3D extent{};
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    uint32_t sampleCount = 1;
    MemoryType memory = MemoryType::GpuOnly;
    TextureUsage usage = TextureUsage::None;
    ResourceState initialState = ResourceState::Undefined;
    SharingMode sharing = SharingMode::Exclusive;
    std::span<const Format> allowedViewFormats;
    const char* debugName = nullptr;
};

struct TextureViewDesc {
    Handle<Texture> texture;
    TextureViewType viewType = TextureViewType::Texture2D;
    Format format = Format::Undefined;
    TextureAspect aspect = TextureAspect::All;
    uint32_t baseMip = 0;
    uint32_t mipCount = 0;
    uint32_t baseArrayLayer = 0;
    uint32_t arrayLayerCount = 0;
    const char* debugName = nullptr;
};

enum class Filter : uint32_t { Nearest, Linear };
enum class AddressMode : uint32_t { Repeat, Mirror, ClampToEdge, ClampToBorder, MirrorOnce };
enum class CompareOp : uint32_t {
    Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always
};
enum class BorderColor : uint32_t { TransparentBlack, OpaqueBlack, OpaqueWhite, Custom };

struct SamplerDesc {
    Filter minFilter = Filter::Linear;
    Filter magFilter = Filter::Linear;
    Filter mipFilter = Filter::Linear;
    AddressMode addressU = AddressMode::Repeat;
    AddressMode addressV = AddressMode::Repeat;
    AddressMode addressW = AddressMode::Repeat;
    float mipLodBias = 0.0f;
    float minLod = 0.0f;
    float maxLod = 1000.0f;
    uint32_t maxAnisotropy = 1;
    CompareOp compare = CompareOp::Never;
    bool enableCompare = false;
    BorderColor border = BorderColor::TransparentBlack;
    Color customBorderColor{};
    const char* debugName = nullptr;
};

enum class LoadOp : uint32_t { Load, Clear, DontCare };
enum class StoreOp : uint32_t { Store, DontCare };

struct RenderPassAttachment {
    Handle<TextureView> view;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    ClearValue clear{};
    bool readOnly = false;
    Handle<TextureView> resolveView;
};

struct RenderPassDesc {
    std::span<const RenderPassAttachment> colorAttachments;
    RenderPassAttachment depthStencil{};
    bool hasDepthStencil = false;
    Rect renderArea{};
    const char* debugName = nullptr;
};

struct TextureSubresourceRange {
    uint32_t baseMip = 0;
    uint32_t mipCount = 0;
    uint32_t baseArrayLayer = 0;
    uint32_t arrayLayerCount = 0;
};

struct BarrierDesc {
    Handle<Buffer> buffer;
    Handle<Texture> texture;
    Handle<AccelerationStructure> accelerationStructure;
    TextureSubresourceRange range{};
    ResourceState before = ResourceState::Undefined;
    ResourceState after = ResourceState::Undefined;
    QueueType srcQueue = QueueType::Graphics;
    QueueType dstQueue = QueueType::Graphics;
    bool queueOwnershipTransfer = false;
};

struct CopyTextureDesc {
    Handle<Texture> dst;
    TextureSubresourceRange dstRange{0, 1, 0, 1};
    Offset3D dstOffset{};
    Handle<Texture> src;
    TextureSubresourceRange srcRange{0, 1, 0, 1};
    Offset3D srcOffset{};
    TextureAspect aspect = TextureAspect::All;
    Extent3D extent{};
};

struct CopyBufferTextureDesc {
    Handle<Buffer> buffer;
    uint64_t bufferOffset = 0;
    uint64_t rowPitch = 0;
    uint64_t slicePitch = 0;
    Handle<Texture> texture;
    TextureSubresourceRange range{0, 1, 0, 1};
    Offset3D textureOffset{};
    TextureAspect aspect = TextureAspect::All;
    Extent3D extent{};
};

struct ResolveTextureDesc {
    Handle<Texture> dst;
    TextureSubresourceRange dstRange{0, 1, 0, 1};
    Offset3D dstOffset{};
    Handle<Texture> src;
    TextureSubresourceRange srcRange{0, 1, 0, 1};
    Offset3D srcOffset{};
    TextureAspect aspect = TextureAspect::All;
    Extent3D extent{};
};

enum class CommandListLevel : uint32_t {
    Primary = 0,    // 可直接提交至 Queue::Submit，可开启/结束 RenderPass 并执行 Secondary
    Secondary = 1,  // 用于 RenderPass 内多线程并行录制，由 Primary::ExecuteSecondary 按序汇入
};

struct RenderPassInheritanceDesc {
    std::span<const Format> colorFormats;
    Format depthStencilFormat = Format::Undefined;
    uint32_t sampleCount = 1;
    bool depthReadOnly = false;
    Rect renderArea{};
};

struct CommandListDesc {
    QueueType queueType = QueueType::Graphics;
    AutomaticBarrierMode automaticBarriers = AutomaticBarrierMode::Inherit;
    bool enableDebugLabels = true;
    const char* debugName = nullptr;
    CommandListLevel level = CommandListLevel::Primary;
    const RenderPassInheritanceDesc* inheritance = nullptr;
};

// ============================================================================
// 4.10 管线固定功能状态
// ============================================================================
enum class PrimitiveTopology : uint32_t {
    PointList, LineList, LineStrip, TriangleList, TriangleStrip,
};
enum class CullMode : uint32_t { None, Front, Back };
enum class FrontFace : uint32_t { CounterClockwise, Clockwise };
enum class BlendFactor : uint32_t {
    Zero, One, SrcColor, OneMinusSrcColor, SrcAlpha, OneMinusSrcAlpha,
    DstColor, OneMinusDstColor, DstAlpha, OneMinusDstAlpha,
    ConstantColor, OneMinusConstantColor, ConstantAlpha, OneMinusConstantAlpha,
    SrcAlphaSaturate,
};
enum class BlendOp : uint32_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class StencilOp : uint32_t {
    Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap,
};

struct VertexBinding {
    uint32_t binding = 0;
    uint32_t stride = 0;
    bool perInstance = false;
    uint32_t instanceStepRate = 1;
};

struct VertexAttribute {
    uint32_t location = 0;
    uint32_t binding = 0;
    Format format = Format::Undefined;
    uint32_t offset = 0;
};

struct VertexInputLayout {
    std::span<const VertexBinding> bindings;
    std::span<const VertexAttribute> attributes;
};

enum class PolygonMode : uint32_t { Fill, Line, Point };

struct RasterizerState {
    CullMode cullMode = CullMode::Back;
    FrontFace frontFace = FrontFace::CounterClockwise;
    PolygonMode polygonMode = PolygonMode::Fill;
    bool depthClampEnable = false;
    bool scissorEnable = true;
    float depthBiasConstant = 0.0f;
    float depthBiasSlope = 0.0f;
    float lineWidth = 1.0f;
};

struct StencilFaceState {
    StencilOp failOp = StencilOp::Keep;
    StencilOp depthFailOp = StencilOp::Keep;
    StencilOp passOp = StencilOp::Keep;
    CompareOp compare = CompareOp::Always;
    uint8_t readMask = 0xFF;
    uint8_t writeMask = 0xFF;
};

struct DepthStencilState {
    bool depthTest = false;
    bool depthWrite = false;
    CompareOp depthCompare = CompareOp::Less;
    bool stencilEnable = false;
    StencilFaceState front{};
    StencilFaceState back{};
};

struct BlendTargetState {
    bool blendEnable = false;
    BlendFactor srcColor = BlendFactor::One;
    BlendFactor dstColor = BlendFactor::Zero;
    BlendOp colorOp = BlendOp::Add;
    BlendFactor srcAlpha = BlendFactor::One;
    BlendFactor dstAlpha = BlendFactor::Zero;
    BlendOp alphaOp = BlendOp::Add;
    uint8_t writeMask = 0x0F;
};

struct BlendState {
    std::span<const BlendTargetState> targets;
    bool alphaToCoverage = false;
    bool independentBlend = false;
};

// ============================================================================
// 4.5 & 4.6 上传与回读描述
// ============================================================================
struct UploadBufferDesc {
    Handle<Buffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct UploadTextureDesc {
    Handle<Texture> texture;
    uint32_t mip = 0;
    uint32_t arrayLayer = 0;
    TextureAspect aspect = TextureAspect::All;
    uint32_t mipCount = 1;
    uint32_t arrayLayerCount = 1;
    Extent3D extent{};
    const void* data = nullptr;
    uint64_t dataSize = 0;
    uint64_t rowPitch = 0;
    uint64_t slicePitch = 0;
    uint64_t arrayLayerPitch = 0;
};

struct ReadbackDesc {
    Handle<Buffer> stagingBuffer;
    Handle<Texture> texture;
    uint32_t mip = 0;
    uint32_t arrayLayer = 0;
    TextureAspect aspect = TextureAspect::All;
    Extent3D extent{};
    uint64_t bufferOffset = 0;
    uint64_t rowPitch = 0;
    Handle<Buffer> srcBuffer{};   // 非空时执行 Buffer -> ReadbackBuffer 异步回读
    uint64_t srcOffset = 0;
    uint64_t srcSize = 0;
    Offset3D textureOffset{};     // 纹理区域回读起始像素偏移（如 1x1 Visibility Buffer 拾取）
};

struct ReadbackTicket {
    SubmissionToken ready{};
    Handle<Buffer> stagingBuffer;
    uint64_t bufferOffset = 0;
    uint64_t size = 0;
    uint64_t stagingSize = 0;
    uint64_t rowPitch = 0;
    uint32_t tightRowBytes = 0;
    uint32_t rowCount = 0;
    Extent3D extent{};
};

// ============================================================================
// 4.7 绑定模型描述
// ============================================================================
enum class BindingType : uint32_t {
    UniformBuffer,
    ReadOnlyStorageBuffer,
    StorageBuffer,
    SampledTexture,
    StorageTexture,
    Sampler,
    CombinedTextureSampler,
    BindlessTable,
    AccelerationStructure,
};

struct BindingLayoutItem {
    uint32_t binding = 0;
    BindingType type = BindingType::UniformBuffer;
    uint32_t arrayCount = 1;
    ShaderStageFlags stageMask = ShaderStageFlags::None;
    bool immutableSampler = false;
    Handle<Sampler> sampler;
};

struct BindingLayoutDesc {
    std::span<const BindingLayoutItem> items;
    const char* debugName = nullptr;
};

struct BindingItem {
    uint32_t binding = 0;
    uint32_t arrayElement = 0;
    Handle<Buffer> buffer;
    Handle<BufferView> bufferView;
    Handle<TextureView> textureView;
    Handle<Sampler> sampler;
    Handle<AccelerationStructure> accelerationStructure;
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct BindingSetDesc {
    Handle<BindingLayout> layout;
    std::span<const BindingItem> items;
    const char* debugName = nullptr;
};

// ============================================================================
// 4.8 Shader, PipelineLayout, Pipeline
// ============================================================================
struct ShaderDesc {
    ShaderStage stage = ShaderStage::Vertex;
    ShaderLanguage language = ShaderLanguage::Unknown;
    std::span<const std::byte> bytecode;
    const char* entryPoint = "main";
    const char* debugName = nullptr;
};

struct ShaderResourceBinding {
    uint32_t set = 0;
    uint32_t binding = 0;
    BindingType type = BindingType::UniformBuffer;
    uint32_t arrayCount = 1;
    ShaderStageFlags stageMask = ShaderStageFlags::None;
};

struct ShaderVertexInput {
    uint32_t location = 0;
    Format format = Format::Undefined;
};

struct ShaderReflection {
    std::span<const ShaderResourceBinding> resources;
    std::span<const ShaderVertexInput> vertexInputs;
    uint32_t pushConstantSize = 0;
    uint32_t workgroupSize[3] = {0, 0, 0};
};

struct PipelineLayoutDesc {
    std::span<const Handle<BindingLayout>> bindingLayouts;
    uint32_t pushConstantSize = 0;
    const char* debugName = nullptr;
};

enum class PipelineType : uint32_t { Graphics, Compute, Mesh };
enum class PipelineStatus : uint32_t { Compiling, Ready, Failed, Invalid };

struct PipelineDesc {
    PipelineType type = PipelineType::Graphics;
    Handle<Shader> vertexShader;
    Handle<Shader> fragmentShader;
    Handle<Shader> computeShader;
    Handle<Shader> meshShader;
    Handle<Shader> taskShader;
    Handle<PipelineLayout> layout;
    VertexInputLayout vertexInput{};
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    RasterizerState rasterizer{};
    DepthStencilState depthStencil{};
    BlendState blend{};
    std::span<const Format> renderTargetFormats;
    Format depthFormat = Format::Undefined;
    uint32_t sampleCount = 1;
    const char* debugName = nullptr;
};

// ============================================================================
// 4.11 受控原生句柄与导入
// ============================================================================
enum class NativeTypeTag : uint32_t {
    VulkanInstance, VulkanPhysicalDevice, VulkanDevice, VulkanQueue,
    D3D12Device, D3D12CommandQueue, D3D12Fence,
    MetalDevice, MetalCommandQueue, MetalCommandBuffer,
    PlatformWindowHandle, PlatformDisplayHandle,
    VulkanImage, D3D12Resource, MetalTexture,
};

struct NativeHandle {
    NativeTypeTag type = NativeTypeTag::VulkanDevice;
    void* handle = nullptr;
};

struct NativeTextureImportDesc {
    NativeHandle native{};
    TextureType type = TextureType::Texture2D;
    Format format = Format::Undefined;
    Extent3D extent{};
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    uint32_t sampleCount = 1;
    TextureUsage usage = TextureUsage::Sampled;
    ResourceState initialState = ResourceState::Undefined;
    SharingMode sharing = SharingMode::Exclusive;
    bool transferOwnership = false;
    const char* debugName = nullptr;
};

// ============================================================================
// 4.12 QueryPool & 4.13 Stats
// ============================================================================
enum class QueryType : uint32_t { Timestamp, Occlusion, PipelineStatistics };

enum class PipelineStatisticFlags : uint32_t {
    None                      = 0,
    InputAssemblyVertices     = 1u << 0,
    InputAssemblyPrimitives   = 1u << 1,
    VertexShaderInvocations   = 1u << 2,
    FragmentShaderInvocations = 1u << 4,
    ComputeShaderInvocations  = 1u << 5,
    ClipperInvocations        = 1u << 6,
    ClipperPrimitivesOut      = 1u << 7,
};
template <> struct EnableBitmaskOperators<PipelineStatisticFlags> : std::true_type {};

struct QueryPoolDesc {
    QueryType type = QueryType::Timestamp;
    uint32_t count = 0;
    PipelineStatisticFlags statistics = PipelineStatisticFlags::None;
    const char* debugName = nullptr;
};

struct PipelineStatisticsData {
    uint64_t inputAssemblyVertices = 0;
    uint64_t inputAssemblyPrimitives = 0;
    uint64_t vertexShaderInvocations = 0;
    uint64_t fragmentShaderInvocations = 0;
    uint64_t computeShaderInvocations = 0;
    uint64_t clipperInvocations = 0;
    uint64_t clipperPrimitivesOut = 0;
};

struct QueryResult {
    uint64_t value = 0;
    PipelineStatisticsData pipelineStats{};
    bool available = false;
};

struct MemoryStats {
    uint64_t resourceBytes = 0;
    uint64_t stagingBytes = 0;
    uint64_t readbackBytes = 0;
    uint64_t pendingDeleteBytes = 0;
    uint64_t pendingDeletes = 0;
};

struct PipelineStats {
    uint64_t cacheHits = 0;
    uint64_t compiles = 0;
    uint64_t asyncCompiles = 0;
    uint64_t failedCompiles = 0;
    uint64_t livePipelines = 0;
};

struct FrameStats {
    uint64_t frameIndex = 0;
    uint64_t commandListsAcquired = 0;
    uint64_t barriers = 0;
    uint64_t uploadFlushes = 0;
    uint64_t uploadBytes = 0;
    uint64_t drawCalls = 0;
    uint64_t dispatchCalls = 0;
};

struct StatsSnapshot {
    bool enabled = false;
    MemoryStats memory{};
    PipelineStats pipelines{};
    FrameStats frame{};
};

// ============================================================================
// 4.14 BindlessHeap 描述
// ============================================================================
enum class BindlessType : uint32_t { SampledTexture, StorageTexture, Sampler, Buffer };

struct BindlessIndex {
    BindlessType type = BindlessType::SampledTexture;
    uint32_t slot = 0;
    uint32_t generation = 0;
    uint32_t heapId = 0;

    bool IsValid() const { return slot != 0 && heapId != 0; }
};

struct BindlessHeapDesc {
    uint32_t sampledTextures = 0;
    uint32_t storageTextures = 0;
    uint32_t samplers = 0;
    uint32_t buffers = 0;
    const char* debugName = nullptr;
};

// ============================================================================
// 4.15 TransientResourcePool 描述
// ============================================================================
struct TransientPassSyncEdge {
    uint32_t srcPass = 0;  // 1-indexed pass guaranteed to finish before dstPass starts
    uint32_t dstPass = 0;  // 1-indexed pass
};

struct TransientTextureDesc {
    TextureDesc desc{};
    uint32_t firstUse = 0;
    uint32_t lastUse = 0;
    // Optional exact 1-indexed pass list using this resource. When non-empty and
    // DeclarePassSyncGraph() is active, aliasing checks require strict DAG happens-before
    // across all passes in `usePasses` instead of linear [firstUse, lastUse].
    std::span<const uint32_t> usePasses{};
};

struct TransientBufferDesc {
    BufferDesc desc{};
    uint32_t firstUse = 0;
    uint32_t lastUse = 0;
    std::span<const uint32_t> usePasses{};
};

struct TransientPoolDesc {
    uint64_t budgetBytes = 0;
    uint32_t maxLiveTextures = kUnlimited;
    uint32_t maxLiveBuffers = kUnlimited;
    const char* debugName = nullptr;
};

// ============================================================================
// 4.16 ~ 4.18 光追与网格着色描述
// ============================================================================
enum class AccelerationStructureType : uint32_t { BottomLevel, TopLevel };
enum class AccelerationStructureBuildMode : uint32_t { Build, Update };
enum class AccelerationStructureCopyMode : uint32_t { Clone, Compact };

enum class AccelerationStructureBuildFlags : uint32_t {
    None            = 0,
    PreferFastTrace = 1u << 0,
    PreferFastBuild = 1u << 1,
    MinimizeMemory  = 1u << 2,
};
template <> struct EnableBitmaskOperators<AccelerationStructureBuildFlags> : std::true_type {};

enum class AccelerationStructureInstanceFlags : uint8_t {
    None                          = 0,
    TriangleCullDisable           = 1u << 0,
    TriangleFrontCounterClockwise = 1u << 1,
    ForceOpaque                   = 1u << 2,
    ForceNoOpaque                 = 1u << 3,
};
template <> struct EnableBitmaskOperators<AccelerationStructureInstanceFlags> : std::true_type {};

// 64 字节二进制兼容 TLAS 实例结构（4.16）
struct alignas(16) AccelerationStructureInstance {
    float transform[3][4] = {};
    uint32_t instanceCustomIndexAndMask = 0;  // 低 24 位 customIndex, 高 8 位 mask
    uint32_t sbtRecordOffsetAndFlags = 0;     // 低 24 位 sbtOffset, 高 8 位 flags
    uint64_t accelerationStructureAddress = 0;
};
static_assert(sizeof(AccelerationStructureInstance) == 64, "TLAS instance must be 64 bytes");

struct TriangleGeometryDesc {
    Handle<Buffer> vertexBuffer;
    uint64_t vertexOffset = 0;
    uint32_t vertexCount = 0;
    uint32_t vertexStride = 12;
    Handle<Buffer> indexBuffer;
    uint64_t indexOffset = 0;
    uint32_t indexCount = 0;
    IndexFormat indexFormat = IndexFormat::UInt32;
    bool opaque = true;
};

struct AabbGeometryDesc {
    Handle<Buffer> buffer;
    uint64_t offset = 0;
    uint32_t count = 0;
    uint32_t stride = 24;
};

struct GeometryDesc {
    enum class Kind : uint32_t { Triangles, Aabbs } kind = Kind::Triangles;
    TriangleGeometryDesc triangles{};
    AabbGeometryDesc aabbs{};
};

struct AccelerationStructureDesc {
    AccelerationStructureType type = AccelerationStructureType::BottomLevel;
    std::span<const GeometryDesc> geometries;
    uint32_t maxInstanceCount = 0;
    uint64_t explicitSize = 0;
    Handle<AccelerationStructure> compactSource;
    bool allowUpdate = false;
    bool allowCompaction = false;
    const char* debugName = nullptr;
};

struct AccelerationStructureBuildDesc {
    Handle<AccelerationStructure> dst;
    AccelerationStructureBuildMode mode = AccelerationStructureBuildMode::Build;
    AccelerationStructureBuildFlags flags = AccelerationStructureBuildFlags::None;
    std::span<const GeometryDesc> geometries;
    Handle<Buffer> instanceBuffer;
    uint64_t instanceOffset = 0;
    uint32_t instanceCount = 0;
};

struct AccelerationStructureBuildSizes {
    uint64_t resultBytes = 0;
    uint64_t buildScratchBytes = 0;
    uint64_t updateScratchBytes = 0;
};

enum class SbtRegion : uint32_t { RayGen = 0, Miss = 1, Hit = 2, Callable = 3 };

struct ShaderBindingTableDesc {
    Handle<RayTracingPipeline> pipeline;
    uint32_t rayGenRecords = 1;
    uint32_t missRecords = 0;
    uint32_t hitRecords = 0;
    uint32_t callableRecords = 0;
    uint32_t maxLocalDataSize = 0;
    bool allowLocalDataUpdate = false;
    const char* debugName = nullptr;
};

struct SbtRecord {
    SbtRegion region = SbtRegion::RayGen;
    uint32_t index = 0;
    uint32_t groupIndex = 0;
    std::span<const std::byte> localData;
};

struct ShaderGroupDesc {
    ShaderStage type = ShaderStage::RayGen;
    Handle<Shader> shader;
    Handle<Shader> closestHit;
    Handle<Shader> anyHit;
    Handle<Shader> intersection;
};

struct RayTracingPipelineDesc {
    Handle<PipelineLayout> layout;
    std::span<const ShaderGroupDesc> groups;
    uint32_t maxRecursionDepth = 1;
    uint32_t maxPayloadSize = 0;
    uint32_t maxAttributeSize = 8;
    const char* debugName = nullptr;
};

struct DispatchRaysDesc {
    Handle<ShaderBindingTable> sbt;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 1;
    uint32_t rayGenIndex = 0;
    uint32_t missIndex = 0;
    uint32_t hitGroupIndex = 0;
    uint32_t callableIndex = 0;
};

struct DispatchRaysIndirectDesc {
    Handle<ShaderBindingTable> sbt;
    Handle<Buffer> args;
    uint64_t argsOffset = 0;
    uint32_t rayGenIndex = 0;
    uint32_t missIndex = 0;
    uint32_t hitGroupIndex = 0;
    uint32_t callableIndex = 0;
};

}  // namespace rhi
