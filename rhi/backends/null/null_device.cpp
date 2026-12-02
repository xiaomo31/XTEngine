#include "null_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rhi {

namespace null_backend {

namespace {
std::atomic<DeviceId> g_nextDeviceId{1};
std::mutex g_capsOverrideMutex;
std::optional<Caps> g_nullCapsOverride;

uint32_t ComputeMaxMipLevels(Extent3D e) {
    uint32_t m = std::max({e.width, e.height, e.depth});
    uint32_t levels = 0;
    while (m > 0) {
        ++levels;
        m >>= 1;
    }
    return levels;
}

uint64_t AlignUp(uint64_t v, uint64_t align) {
    if (align <= 1) return v;
    return (v + align - 1) / align * align;
}

uint64_t EstimateTextureBytes(const TextureDesc& d) {
    FormatInfo fi = GetStaticFormatInfo(d.format, TextureAspect::All);
    uint64_t bpb = fi.bytesPerBlock > 0 ? fi.bytesPerBlock : 4;
    uint64_t bx = (d.extent.width + fi.blockExtent.width - 1) / fi.blockExtent.width;
    uint64_t by = (d.extent.height + fi.blockExtent.height - 1) / fi.blockExtent.height;
    return bx * by * std::max<uint32_t>(1, d.extent.depth) * bpb *
           std::max<uint32_t>(1, d.arrayLayers) * std::max<uint32_t>(1, d.sampleCount);
}

}  // namespace

Caps MakeDefaultNullCaps() {
    Caps c{};
    c.apiVersion = 100;
    c.backendName = "Null";
    c.shaderLanguage = ShaderLanguage::SPIRV;

    c.computeShader = true;
    c.bindless = true;
    c.bindlessUpdateAfterBind = true;
    c.bindlessPartiallyBound = true;
    c.dynamicRendering = true;
    c.bufferDeviceAddress = true;
    c.rayTracing = true;
    c.rayTracingUpdate = true;
    c.rayTracingCompaction = true;
    c.rayTracingIndirect = true;
    c.rayQuery = true;
    c.meshShader = true;
    c.meshShaderIndirect = true;
    c.taskShader = true;
    c.timelineFence = true;
    c.indirectDraw = true;
    c.multiDrawIndirectCount = true;
    c.indirectDispatch = true;
    c.timestampQuery = true;
    c.occlusionQuery = true;
    c.pipelineStatisticsQuery = true;
    c.asyncPipelineCompile = true;
    c.pipelineCachePersistence = true;
    c.copyQueue = true;
    c.computeQueue = true;
    c.poolBindingSets = true;
    c.memoryAliasing = true;
    c.msaaResolve = true;
    c.depthResolve = true;
    c.timestampAtBlit = true;
    c.wireframe = true;
    c.pointFillMode = true;
    c.wideLines = true;
    c.vertexAttributeDivisor = true;
    c.depthClamp = true;
    c.customBorderColor = true;

    c.maxTexture2DDimension = 16384;
    c.maxTexture3DDimension = 2048;
    c.maxTextureArrayLayers = 2048;
    c.maxBufferSizeMB = 4096;
    c.maxStorageBufferRange = 128u * 1024u * 1024u;
    c.maxUniformBufferRange = 65536;
    c.maxFramebufferWidth = 16384;
    c.maxFramebufferHeight = 16384;
    c.maxVertexInputStride = 2048;
    c.maxBindingSets = 8;
    c.maxBindingsPerSet = 64;
    c.maxPushConstantSize = 256;
    c.maxVertexBuffers = 16;
    c.maxColorAttachments = 8;
    c.supportedSampleCounts = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3);  // 1x,2x,4x,8x
    c.maxComputeWorkgroupSize[0] = 1024;
    c.maxComputeWorkgroupSize[1] = 1024;
    c.maxComputeWorkgroupSize[2] = 64;
    c.maxFramesInFlight = 3;
    c.timestampFrequencyHz = 1000000000ull;  // 1 GHz
    c.maxQueriesPerPool = 4096;
    c.maxBindlessDescriptors = 65536;
    c.maxBindlessSampledTextures = 16384;
    c.maxBindlessStorageTextures = 4096;
    c.maxBindlessSamplers = 2048;
    c.maxBindlessBuffers = 16384;
    c.maxSamplerAnisotropy = 16;
    c.maxDrawIndirectCount = 1024;
    c.maxRayRecursionDepth = 8;
    c.maxRayDispatchInvocations = kUnlimited;
    c.maxRayPayloadSize = 128;
    c.maxRayAttributeSize = 32;
    c.maxSbtRecords = 4096;
    c.maxMeshOutputVertices = 256;
    c.maxMeshOutputPrimitives = 256;
    c.maxMeshWorkgroupSize[0] = 128;
    c.maxMeshWorkgroupSize[1] = 128;
    c.maxMeshWorkgroupSize[2] = 64;

    c.minUniformBufferOffsetAlignment = 256;
    c.minStorageBufferOffsetAlignment = 16;
    c.minBufferCopyOffsetAlignment = 4;
    c.minBufferCopyRowPitchAlignment = 4;
    c.optimalBufferCopyOffsetAlignment = 512;
    c.optimalBufferCopyRowPitchAlignment = 256;
    return c;
}

void SetNullCapsOverride(std::optional<Caps> overrideCaps) {
    std::lock_guard<std::mutex> lock(g_capsOverrideMutex);
    g_nullCapsOverride = std::move(overrideCaps);
}

static Caps GetActiveNullCaps() {
    std::lock_guard<std::mutex> lock(g_capsOverrideMutex);
    if (g_nullCapsOverride.has_value()) return *g_nullCapsOverride;
    return MakeDefaultNullCaps();
}

// ============================================================================
// NullDevice 构造与销毁
// ============================================================================
NullDevice::NullDevice(DeviceId id, const AdapterInfo& adapter, const DeviceDesc& desc)
    : statsEnabled_(desc.enableStats),
      id_(id),
      adapterInfo_(adapter),
      caps_(adapter.capsPreview),
      defaultAutoBarriers_(desc.enableAutomaticBarriersDefault),
      framesInFlight_(desc.framesInFlight),
      debugLayer_(desc.enableDebugLayer),
      uploadManager_(this),
      readbackManager_(this) {
    std::vector<QueueType> qtypes;
    if (desc.requestedQueues.empty()) {
        qtypes.push_back(QueueType::Graphics);
    } else {
        qtypes.assign(desc.requestedQueues.begin(), desc.requestedQueues.end());
    }
    uint32_t qid = 1;
    for (QueueType qt : qtypes) {
        queues_.push_back(std::make_unique<NullQueue>(this, qt, qid++));
    }
}

NullDevice::~NullDevice() {
    // 析构函数不得隐式等待 GPU，仅清理尚未释放的内存对象（3.3）
    if (!isShutdown_.load(std::memory_order_acquire)) {
        (void)Shutdown();
    }
}

Result NullDevice::CheckUsable() const {
    if (isShutdown_.load(std::memory_order_acquire)) {
        return Result::Failure(ErrorCode::InvalidState, "Device has been shut down");
    }
    ErrorCode fatal = fatalCode_.load(std::memory_order_acquire);
    if (fatal != ErrorCode::Ok) {
        std::lock_guard<std::mutex> lock(errorMutex_);
        return Result::Failure(fatal, fatalMessage_);
    }
    return Result::Success();
}

void NullDevice::SetFatalError(ErrorCode code, const std::string& msg) {
    ErrorCode expected = ErrorCode::Ok;
    if (fatalCode_.compare_exchange_strong(expected, code, std::memory_order_acq_rel)) {
        std::lock_guard<std::mutex> lock(errorMutex_);
        fatalMessage_ = msg;
        debugLayer_.ReportMessage(Severity::Error, "device", msg.c_str());
    }
}

Result NullDevice::GetLastError() const {
    ErrorCode fatal = fatalCode_.load(std::memory_order_acquire);
    if (fatal == ErrorCode::Ok) return Result::Success();
    std::lock_guard<std::mutex> lock(errorMutex_);
    return Result::Failure(fatal, fatalMessage_);
}

FormatSupport NullDevice::QueryFormatSupport(Format f) const {
    FormatInfo fi = GetStaticFormatInfo(f, TextureAspect::All);
    if (f == Format::Undefined) return FormatSupport::None;
    if (fi.depth || fi.stencil) {
        return FormatSupport::Sampled | FormatSupport::DepthStencil |
               FormatSupport::CopySrc | FormatSupport::CopyDst;
    }
    if (fi.compressed) {
        return FormatSupport::Sampled | FormatSupport::CopySrc | FormatSupport::CopyDst;
    }
    // RGB32* 在主流后端通常仅作顶点格式，不作为纹理/存储格式
    if (f == Format::RGB32Float || f == Format::RGB32Uint || f == Format::RGB32Sint) {
        return FormatSupport::None;
    }
    FormatSupport sup = FormatSupport::Sampled | FormatSupport::ColorAttachment |
                        FormatSupport::CopySrc | FormatSupport::CopyDst;
    if (!fi.srgb) {
        sup |= FormatSupport::Storage;
    }
    return sup;
}

FormatInfo NullDevice::GetFormatInfo(Format f, TextureAspect aspect) const {
    return GetStaticFormatInfo(f, aspect);
}

const ShaderReflection* NullDevice::GetReflection(Handle<Shader> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    NullShaderObj* s = shaders_.Get(h, id_);
    return s ? &s->reflection : nullptr;
}

uint32_t NullDevice::CaptureQueueWatermarks(QueueWatermark out[kMaxQueues]) const {
    uint32_t count = 0;
    for (const auto& q : queues_) {
        if (count < kMaxQueues) {
            out[count++] = QueueWatermark{q.get(), q->GetLastSubmittedValue()};
        }
    }
    return count;
}

NullQueue* NullDevice::FindQueueById(uint32_t queueId) const {
    for (const auto& q : queues_) {
        if (q->GetQueueId() == queueId) return q.get();
    }
    return nullptr;
}

NullQueue* NullDevice::FindQueueByType(QueueType type) const {
    for (const auto& q : queues_) {
        if (q->GetQueueType() == type) return q.get();
    }
    return nullptr;
}

bool NullDevice::IsIssuedQueueSubmitToken(const SubmissionToken& t) const {
    if (!t.IsValid() || t.deviceId != id_) return false;
    NullQueue* q = FindQueueById(t.queueId);
    if (!q) return false;
    return t.value <= q->GetLastSubmittedValue();
}

bool NullDevice::IsSwapChainImageReadyToken(const SubmissionToken& t) const {
    if (!t.IsValid() || t.deviceId != id_) return false;
    std::lock_guard<std::mutex> lock(scTokenMutex_);
    auto it = scLastIssued_.find(t.queueId);
    if (it == scLastIssued_.end()) return false;
    return t.value <= it->second;
}

uint32_t NullDevice::AllocateSwapChainQueueId() {
    std::lock_guard<std::mutex> lock(scTokenMutex_);
    uint32_t id = nextSwapChainQueueId_++;
    scLastIssued_[id] = 0;
    return id;
}

SubmissionToken NullDevice::IssueSwapChainImageReadyToken(uint32_t swapChainQueueId) {
    std::lock_guard<std::mutex> lock(scTokenMutex_);
    FenceValue v = ++scLastIssued_[swapChainQueueId];
    return SubmissionToken{id_, swapChainQueueId, v};
}

bool NullDevice::TryConsumeSwapChainToken(const SubmissionToken& t) {
    std::lock_guard<std::mutex> lock(scTokenMutex_);
    auto key = std::make_pair(t.queueId, t.value);
    if (scConsumed_.count(key) > 0) return false;
    scConsumed_.insert(key);
    return true;
}

void NullDevice::UnconsumeSwapChainToken(const SubmissionToken& t) {
    std::lock_guard<std::mutex> lock(scTokenMutex_);
    scConsumed_.erase(std::make_pair(t.queueId, t.value));
}

bool NullDevice::IsSwapChainTokenConsumed(const SubmissionToken& t) const {
    std::lock_guard<std::mutex> lock(scTokenMutex_);
    return scConsumed_.count(std::make_pair(t.queueId, t.value)) > 0;
}

bool NullDevice::IsTokenComplete(const SubmissionToken& t) const {
    if (isShutdown_.load(std::memory_order_acquire) || IsFatal()) return false;
    if (!IsIssuedQueueSubmitToken(t)) return false;  // 自动排除 SwapChain imageReady 凭据
    NullQueue* q = FindQueueById(t.queueId);
    return q && q->GetCompletedValue() >= t.value;
}

Result NullDevice::WaitForToken(const SubmissionToken& t, uint64_t timeoutNs) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!IsIssuedQueueSubmitToken(t)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "WaitForToken requires a valid issued queue SubmissionToken");
    }
    NullQueue* q = FindQueueById(t.queueId);
    return q->GetNullFence().Wait(t.value, timeoutNs);
}

// ============================================================================
// Buffer & BufferView & MapBuffer
// ============================================================================
Result NullDevice::CreateBuffer(const BufferDesc& desc, Handle<Buffer>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    if (desc.size == 0 || desc.usage == BufferUsage::None) {
        return Result::Failure(ErrorCode::InvalidArgument, "Buffer size > 0 and usage != None required");
    }
    if (desc.initialState != ResourceState::Undefined &&
        desc.initialState != ResourceState::Common) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Buffer initialState must be Undefined or Common");
    }
    if (caps_.maxBufferSizeMB != kUnlimited) {
        uint64_t maxBytes = static_cast<uint64_t>(caps_.maxBufferSizeMB) * 1024ull * 1024ull;
        if (desc.size > maxBytes) {
            return Result::Failure(ErrorCode::Unsupported, "Buffer size exceeds Caps.maxBufferSizeMB");
        }
    }
    if (Has(desc.usage, BufferUsage::DeviceAddress) && !caps_.bufferDeviceAddress) {
        return Result::Failure(ErrorCode::Unsupported, "BufferUsage::DeviceAddress unsupported");
    }
    // MemoryType 与 BufferUsage 兼容性（4.10 & Q-61）
    if (desc.memory == MemoryType::Upload) {
        if (Has(desc.usage, BufferUsage::CopyDst)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Upload buffer cannot declare BufferUsage::CopyDst");
        }
    } else if (desc.memory == MemoryType::Readback) {
        if (desc.usage != BufferUsage::CopyDst) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Readback buffer may only declare BufferUsage::CopyDst");
        }
    }

    auto obj = std::make_unique<NullBufferObj>();
    obj->info.size = desc.size;
    obj->info.usage = desc.usage;
    obj->info.memory = desc.memory;
    obj->info.structuredStride = desc.structuredStride;
    if (Has(desc.usage, BufferUsage::DeviceAddress)) {
        uint64_t allocSize = AlignUp(desc.size, 256);
        obj->info.deviceAddress = nextDeviceAddress_.fetch_add(allocSize, std::memory_order_acq_rel);
    }
    obj->sharing = desc.sharing;
    obj->initialState = desc.initialState;
    if (desc.debugName) obj->debugName = desc.debugName;

    uint64_t physicalSize = desc.size;
    if (Has(desc.usage, BufferUsage::Uniform)) {
        physicalSize = AlignUp(physicalSize, caps_.minUniformBufferOffsetAlignment);
    }
    // 防止极大测试缓冲（如测试 maxBufferSizeMB）在 Null 后端 OOM：上限 64MB 实际后备内存
    if (physicalSize <= 64ull * 1024ull * 1024ull) {
        obj->data.resize(static_cast<size_t>(physicalSize), std::byte{0});
    }

    out = buffers_.Allocate(id_, std::move(obj));
    if (statsEnabled_) {
        if (desc.memory == MemoryType::Readback) {
            statReadbackBytes_.fetch_add(desc.size, std::memory_order_relaxed);
        } else {
            statResourceBytes_.fetch_add(desc.size, std::memory_order_relaxed);
        }
    }
    return Result::Success();
}

Result NullDevice::CreateBufferView(const BufferViewDesc& desc, Handle<BufferView>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    ErrorCode ec = buffers_.Validate(desc.buffer, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    NullBufferObj* buf = buffers_.Get(desc.buffer, id_);
    if (!Has(buf->info.usage, BufferUsage::Storage)) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "BufferView requires source Buffer to declare BufferUsage::Storage");
    }

    bool hasFormat = (desc.format != Format::Undefined);
    bool hasStride = (desc.stride != 0);
    if (hasFormat == hasStride) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "BufferViewDesc must set exactly one of format or stride");
    }
    if (desc.offset >= buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "BufferView offset out of bounds");
    }
    uint64_t resolvedSize = (desc.size == 0) ? (buf->info.size - desc.offset) : desc.size;
    if (resolvedSize == 0 || desc.offset + resolvedSize > buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "BufferView range out of bounds");
    }
    if (desc.offset % caps_.minStorageBufferOffsetAlignment != 0) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "BufferView offset not aligned to minStorageBufferOffsetAlignment");
    }
    if (hasStride) {
        if (buf->info.structuredStride != 0 && buf->info.structuredStride != desc.stride) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "BufferView stride must match Buffer structuredStride");
        }
        if (desc.offset % desc.stride != 0 || resolvedSize % desc.stride != 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Structured BufferView offset/size must be multiples of stride");
        }
    } else {
        FormatInfo fi = GetStaticFormatInfo(desc.format, TextureAspect::All);
        if (fi.compressed || fi.depth || fi.stencil || fi.srgb || fi.bytesPerBlock == 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Texel BufferView format must be uncompressed, non-depth, non-sRGB");
        }
        if (desc.offset % fi.bytesPerBlock != 0 || resolvedSize % fi.bytesPerBlock != 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Texel BufferView offset/size must be multiples of bytesPerBlock");
        }
        if (!Has(QueryFormatSupport(desc.format), FormatSupport::Sampled)) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "Texel BufferView format unsupported on device");
        }
    }
    if (caps_.maxStorageBufferRange != kUnlimited && resolvedSize > caps_.maxStorageBufferRange) {
        return Result::Failure(ErrorCode::Unsupported,
                               "BufferView size exceeds Caps.maxStorageBufferRange");
    }

    auto obj = std::make_unique<NullBufferViewObj>();
    obj->buffer = desc.buffer;
    obj->offset = desc.offset;
    obj->size = resolvedSize;
    obj->format = desc.format;
    obj->stride = desc.stride;
    if (desc.debugName) obj->debugName = desc.debugName;
    out = bufferViews_.Allocate(id_, std::move(obj));
    return Result::Success();
}

BufferInfo NullDevice::GetBufferInfo(Handle<Buffer> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return {};
    NullBufferObj* b = buffers_.Get(h, id_);
    return b ? b->info : BufferInfo{};
}

Result NullDevice::MapBuffer(Handle<Buffer> h, void** outMapped) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!outMapped) return Result::Failure(ErrorCode::InvalidArgument, "outMapped is null");
    *outMapped = nullptr;

    ErrorCode ec = buffers_.Validate(h, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    NullBufferObj* b = buffers_.Get(h, id_);
    if (b->info.memory != MemoryType::Upload) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "MapBuffer only allows MemoryType::Upload buffers");
    }
    if (b->mapped) {
        return Result::Failure(ErrorCode::AlreadyInUse, "Buffer is already mapped");
    }
    b->mapped = true;
    *outMapped = b->data.data();
    return Result::Success();
}

void NullDevice::UnmapBuffer(Handle<Buffer> h) {
    if (isShutdown_.load(std::memory_order_acquire)) {
        debugLayer_.ReportMessage(Severity::Warning, "validation", "UnmapBuffer called after Shutdown");
        return;
    }
    NullBufferObj* b = buffers_.Get(h, id_);
    if (!b || b->info.memory != MemoryType::Upload || !b->mapped) {
        debugLayer_.ReportMessage(Severity::Warning, "validation",
                                  "UnmapBuffer called on invalid or unmapped buffer");
        return;
    }
    b->mapped = false;
}

// ============================================================================
// Texture & TextureView
// ============================================================================
static Result ValidateTextureDescCommon(const Caps& caps, const NullDevice& dev,
                                        const TextureDesc& d, bool allowPresent) {
    if (d.format == Format::Undefined || d.usage == TextureUsage::None) {
        return Result::Failure(ErrorCode::InvalidArgument, "Texture format/usage invalid");
    }
    if (!allowPresent && Has(d.usage, TextureUsage::Present)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "CreateTexture cannot declare TextureUsage::Present");
    }
    if (d.memory != MemoryType::GpuOnly) {
        return Result::Failure(ErrorCode::Unsupported, "Textures only support MemoryType::GpuOnly");
    }
    if (d.initialState != ResourceState::Undefined &&
        d.initialState != ResourceState::Common) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Texture initialState must be Undefined or Common");
    }
    if (!IsPowerOfTwo(d.sampleCount)) {
        return Result::Failure(ErrorCode::InvalidArgument, "sampleCount must be a power of two");
    }
    uint32_t sampleBit = SampleCountToBit(d.sampleCount);
    if (sampleBit == 0 || (caps.supportedSampleCounts & sampleBit) == 0) {
        return Result::Failure(ErrorCode::Unsupported, "sampleCount not supported by Caps");
    }
    if (d.extent.width == 0 || d.extent.height == 0 || d.extent.depth == 0 || d.arrayLayers == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Texture extent/arrayLayers must be >= 1");
    }

    FormatInfo fi = GetStaticFormatInfo(d.format, TextureAspect::All);
    if (d.sampleCount > 1) {
        if (d.type != TextureType::Texture2D || d.mipLevels != 1 || fi.compressed ||
            Has(d.usage, TextureUsage::Storage)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Multisample texture must be Texture2D, mipLevels==1, uncompressed, non-Storage");
        }
    }
    switch (d.type) {
        case TextureType::Texture1D:
            if (d.extent.height != 1 || d.extent.depth != 1 || d.sampleCount != 1 || fi.compressed) {
                return Result::Failure(ErrorCode::InvalidArgument, "Invalid Texture1D dimensions/format");
            }
            if (caps.maxTexture2DDimension != kUnlimited && d.extent.width > caps.maxTexture2DDimension) {
                return Result::Failure(ErrorCode::Unsupported, "Texture1D width exceeds Caps");
            }
            break;
        case TextureType::Texture2D:
            if (d.extent.depth != 1) {
                return Result::Failure(ErrorCode::InvalidArgument, "Texture2D depth must be 1");
            }
            if (caps.maxTexture2DDimension != kUnlimited &&
                (d.extent.width > caps.maxTexture2DDimension ||
                 d.extent.height > caps.maxTexture2DDimension)) {
                return Result::Failure(ErrorCode::Unsupported, "Texture2D extent exceeds Caps");
            }
            break;
        case TextureType::Texture3D:
            if (caps.maxTexture3DDimension == 0) {
                return Result::Failure(ErrorCode::Unsupported, "Texture3D not supported");
            }
            if (d.arrayLayers != 1 || d.sampleCount != 1 ||
                Has(d.usage, TextureUsage::ColorAttachment) ||
                Has(d.usage, TextureUsage::DepthStencil)) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Texture3D requires arrayLayers==1, sampleCount==1, no attachment usage");
            }
            if (caps.maxTexture3DDimension != kUnlimited &&
                (d.extent.width > caps.maxTexture3DDimension ||
                 d.extent.height > caps.maxTexture3DDimension ||
                 d.extent.depth > caps.maxTexture3DDimension)) {
                return Result::Failure(ErrorCode::Unsupported, "Texture3D extent exceeds Caps");
            }
            break;
        case TextureType::Cube:
            if (d.extent.width != d.extent.height || d.extent.depth != 1 ||
                d.sampleCount != 1 || (d.arrayLayers % 6) != 0) {
                return Result::Failure(ErrorCode::InvalidArgument, "Invalid Cube texture parameters");
            }
            if (caps.maxTexture2DDimension != kUnlimited && d.extent.width > caps.maxTexture2DDimension) {
                return Result::Failure(ErrorCode::Unsupported, "Cube extent exceeds Caps");
            }
            break;
    }

    if (caps.maxTextureArrayLayers != kUnlimited && d.arrayLayers > caps.maxTextureArrayLayers) {
        return Result::Failure(ErrorCode::Unsupported, "Texture arrayLayers exceeds Caps");
    }
    if (fi.compressed) {
        if ((d.extent.width % fi.blockExtent.width) != 0 ||
            (d.extent.height % fi.blockExtent.height) != 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Compressed texture mip 0 extent must be multiple of blockExtent");
        }
    }
    uint32_t maxMips = ComputeMaxMipLevels(d.extent);
    if (d.mipLevels < 1 || d.mipLevels > maxMips) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid mipLevels");
    }

    // 用途与 FormatSupport 校验
    FormatSupport sup = dev.QueryFormatSupport(d.format);
    if ((Has(d.usage, TextureUsage::Sampled) && !Has(sup, FormatSupport::Sampled)) ||
        (Has(d.usage, TextureUsage::Storage) && !Has(sup, FormatSupport::Storage)) ||
        (Has(d.usage, TextureUsage::ColorAttachment) && !Has(sup, FormatSupport::ColorAttachment)) ||
        (Has(d.usage, TextureUsage::DepthStencil) && !Has(sup, FormatSupport::DepthStencil)) ||
        (Has(d.usage, TextureUsage::CopySrc) && !Has(sup, FormatSupport::CopySrc)) ||
        (Has(d.usage, TextureUsage::CopyDst) && !Has(sup, FormatSupport::CopyDst))) {
        return Result::Failure(ErrorCode::Unsupported, "Texture usage not supported for format");
    }

    for (Format vf : d.allowedViewFormats) {
        if (!AreFormatsViewPhysicallyCompatible(d.format, vf)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "allowedViewFormats contains physically incompatible format");
        }
    }
    return Result::Success();
}

Result NullDevice::CreateTexture(const TextureDesc& desc, Handle<Texture>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    r = ValidateTextureDescCommon(caps_, *this, desc, false);
    if (!r.ok()) return r;

    auto obj = std::make_unique<NullTextureObj>();
    obj->info.format = desc.format;
    obj->info.type = desc.type;
    obj->info.extent = desc.extent;
    obj->info.mipLevels = desc.mipLevels;
    obj->info.arrayLayers = desc.arrayLayers;
    obj->info.sampleCount = desc.sampleCount;
    obj->info.usage = desc.usage;
    obj->sharing = desc.sharing;
    obj->initialState = desc.initialState;
    obj->allowedViewFormats.assign(desc.allowedViewFormats.begin(), desc.allowedViewFormats.end());
    if (desc.debugName) obj->debugName = desc.debugName;

    uint64_t bytes = EstimateTextureBytes(desc);
    if (bytes <= 64ull * 1024ull * 1024ull) {
        obj->data.resize(static_cast<size_t>(bytes), std::byte{0});
    }

    out = textures_.Allocate(id_, std::move(obj));
    if (statsEnabled_) {
        statResourceBytes_.fetch_add(bytes, std::memory_order_relaxed);
    }
    return Result::Success();
}

Result NullDevice::CreateTextureView(const TextureViewDesc& desc, Handle<TextureView>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    ErrorCode ec = textures_.Validate(desc.texture, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    NullTextureObj* tex = textures_.Get(desc.texture, id_);

    Format viewFormat = (desc.format == Format::Undefined) ? tex->info.format : desc.format;
    if (viewFormat != tex->info.format) {
        auto it = std::find(tex->allowedViewFormats.begin(), tex->allowedViewFormats.end(), viewFormat);
        if (it == tex->allowedViewFormats.end()) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "TextureView format not in TextureDesc.allowedViewFormats");
        }
    }

    // Aspect 校验（C-54）
    FormatInfo fi = GetStaticFormatInfo(viewFormat, TextureAspect::All);
    if (!fi.depth && !fi.stencil) {
        if (desc.aspect != TextureAspect::All) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Non-depth/stencil format requires TextureAspect::All");
        }
    } else {
        if (desc.aspect == TextureAspect::DepthOnly && !fi.depth) {
            return Result::Failure(ErrorCode::InvalidArgument, "Format has no depth plane");
        }
        if (desc.aspect == TextureAspect::StencilOnly && !fi.stencil) {
            return Result::Failure(ErrorCode::InvalidArgument, "Format has no stencil plane");
        }
    }

    if (desc.baseMip >= tex->info.mipLevels || desc.baseArrayLayer >= tex->info.arrayLayers) {
        return Result::Failure(ErrorCode::InvalidArgument, "TextureView baseMip/baseArrayLayer out of range");
    }
    uint32_t mipCount = (desc.mipCount == 0) ? (tex->info.mipLevels - desc.baseMip) : desc.mipCount;
    uint32_t layerCount = (desc.arrayLayerCount == 0)
                              ? (tex->info.arrayLayers - desc.baseArrayLayer)
                              : desc.arrayLayerCount;
    if (desc.baseMip + mipCount > tex->info.mipLevels ||
        desc.baseArrayLayer + layerCount > tex->info.arrayLayers) {
        return Result::Failure(ErrorCode::InvalidArgument, "TextureView subresource range out of bounds");
    }

    // 视图维度与源纹理类型兼容性校验（4.10）
    bool compat = false;
    switch (tex->info.type) {
        case TextureType::Texture1D:
            compat = (desc.viewType == TextureViewType::Texture1D ||
                      desc.viewType == TextureViewType::Texture1DArray);
            break;
        case TextureType::Texture2D:
            compat = (desc.viewType == TextureViewType::Texture2D ||
                      desc.viewType == TextureViewType::Texture2DArray);
            break;
        case TextureType::Texture3D:
            compat = (desc.viewType == TextureViewType::Texture3D);
            break;
        case TextureType::Cube:
            compat = (desc.viewType == TextureViewType::Cube ||
                      desc.viewType == TextureViewType::CubeArray ||
                      desc.viewType == TextureViewType::Texture2D ||
                      desc.viewType == TextureViewType::Texture2DArray);
            break;
    }
    if (!compat) {
        return Result::Failure(ErrorCode::InvalidArgument, "TextureViewType incompatible with source TextureType");
    }

    if ((desc.viewType == TextureViewType::Texture1D ||
         desc.viewType == TextureViewType::Texture2D ||
         desc.viewType == TextureViewType::Texture3D) &&
        layerCount != 1) {
        return Result::Failure(ErrorCode::InvalidArgument, "Non-array TextureView requires arrayLayerCount == 1");
    }
    if (desc.viewType == TextureViewType::Cube && layerCount != 6) {
        return Result::Failure(ErrorCode::InvalidArgument, "Cube TextureView requires arrayLayerCount == 6");
    }
    if (desc.viewType == TextureViewType::CubeArray && (layerCount == 0 || (layerCount % 6) != 0)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "CubeArray TextureView requires arrayLayerCount multiple of 6");
    }

    auto obj = std::make_unique<NullTextureViewObj>();
    obj->texture = desc.texture;
    obj->viewType = desc.viewType;
    obj->format = viewFormat;
    obj->aspect = desc.aspect;
    obj->baseMip = desc.baseMip;
    obj->mipCount = mipCount;
    obj->baseArrayLayer = desc.baseArrayLayer;
    obj->arrayLayerCount = layerCount;
    if (desc.debugName) obj->debugName = desc.debugName;
    out = textureViews_.Allocate(id_, std::move(obj));
    return Result::Success();
}

TextureInfo NullDevice::GetTextureInfo(Handle<Texture> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return {};
    NullTextureObj* t = textures_.Get(h, id_);
    return t ? t->info : TextureInfo{};
}

// ============================================================================
// Sampler / QueryPool / CommandList / SwapChain
// ============================================================================
Result NullDevice::CreateSampler(const SamplerDesc& desc, Handle<Sampler>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (desc.minLod > desc.maxLod || desc.maxAnisotropy < 1) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid SamplerDesc LOD or anisotropy");
    }
    if (desc.maxAnisotropy > caps_.maxSamplerAnisotropy) {
        return Result::Failure(ErrorCode::Unsupported, "Sampler maxAnisotropy exceeds Caps");
    }
    if (desc.border == BorderColor::Custom && !caps_.customBorderColor) {
        return Result::Failure(ErrorCode::Unsupported, "BorderColor::Custom not supported");
    }

    auto obj = std::make_unique<NullSamplerObj>();
    obj->desc = desc;
    if (desc.debugName) obj->debugName = desc.debugName;
    out = samplers_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result NullDevice::CreateQueryPool(const QueryPoolDesc& desc, Handle<QueryPool>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (desc.count == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "QueryPool count must be > 0");
    }
    if (desc.type == QueryType::Timestamp && (!caps_.timestampQuery || caps_.timestampFrequencyHz == 0)) {
        return Result::Failure(ErrorCode::Unsupported, "Timestamp queries unsupported");
    }
    if (desc.type == QueryType::Occlusion && !caps_.occlusionQuery) {
        return Result::Failure(ErrorCode::Unsupported, "Occlusion queries unsupported");
    }
    if (desc.type == QueryType::PipelineStatistics) {
        if (!caps_.pipelineStatisticsQuery) {
            return Result::Failure(ErrorCode::Unsupported, "PipelineStatistics queries unsupported");
        }
        if (desc.statistics == PipelineStatisticFlags::None) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "PipelineStatistics QueryPool requires at least one flag");
        }
    }
    if (caps_.maxQueriesPerPool != kUnlimited && desc.count > caps_.maxQueriesPerPool) {
        return Result::Failure(ErrorCode::Unsupported, "QueryPool count exceeds Caps.maxQueriesPerPool");
    }

    auto obj = std::make_unique<NullQueryPoolObj>();
    obj->type = desc.type;
    obj->count = desc.count;
    obj->statistics = desc.statistics;
    if (desc.debugName) obj->debugName = desc.debugName;
    obj->resetFlags.assign(desc.count, false);
    obj->results.resize(desc.count);
    out = queryPools_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result NullDevice::GetQueryResults(Handle<QueryPool> h, uint32_t first,
                                   std::span<QueryResult> out, uint64_t timeoutNs) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (timeoutNs == UINT64_MAX) {
        return Result::Failure(ErrorCode::InvalidArgument, "GetQueryResults forbids UINT64_MAX timeout");
    }
    ErrorCode ec = queryPools_.Validate(h, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    NullQueryPoolObj* pool = queryPools_.Get(h, id_);
    if (first > pool->count || out.size() > pool->count - first) {
        return Result::Failure(ErrorCode::InvalidArgument, "Query range out of bounds");
    }
    if (pool->lastWriteQueue && pool->lastWriteValue > 0) {
        if (pool->lastWriteQueue->GetCompletedValue() < pool->lastWriteValue) {
            if (timeoutNs == 0) {
                for (auto& q : out) {
                    q = QueryResult{};
                    q.available = false;
                }
                debugLayer_.ReportMessage(Severity::Info, "query", "Query results not yet ready");
                return Result::Success();
            }
            Result wr = pool->lastWriteQueue->GetTimelineFence()->Wait(pool->lastWriteValue, timeoutNs);
            if (!wr.ok()) return wr;
        }
    }
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = pool->results[first + i];
    }
    return Result::Success();
}

Result NullDevice::CreateCommandList(const CommandListDesc& desc, Handle<CommandList>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!FindQueueByType(desc.queueType)) {
        return Result::Failure(ErrorCode::Unsupported, "Requested queueType not available on Device");
    }
    if (desc.level == CommandListLevel::Secondary) {
        if (desc.queueType != QueueType::Graphics) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "Secondary CommandList only supported on Graphics queue");
        }
        if (!desc.inheritance) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Secondary CommandList requires RenderPassInheritanceDesc");
        }
        const auto& inh = *desc.inheritance;
        if (inh.colorFormats.empty() && inh.depthStencilFormat == Format::Undefined) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "RenderPassInheritanceDesc requires at least one attachment format");
        }
        if (inh.sampleCount == 0 || (inh.sampleCount & (inh.sampleCount - 1)) != 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "RenderPassInheritanceDesc sampleCount must be power of two");
        }
    }
    bool autoBarriers = defaultAutoBarriers_;
    if (desc.automaticBarriers == AutomaticBarrierMode::Enabled) autoBarriers = true;
    else if (desc.automaticBarriers == AutomaticBarrierMode::Disabled) autoBarriers = false;

    auto obj = std::make_unique<NullCommandList>(this, desc, autoBarriers);
    out = commandLists_.Allocate(id_, std::move(obj));
    if (statsEnabled_) {
        statCmdListsAcquired_.fetch_add(1, std::memory_order_relaxed);
    }
    return Result::Success();
}

Result NullDevice::CreateManagedSwapChainImage(const TextureDesc& desc, Handle<Texture>& outTex,
                                               Handle<TextureView>& outView) {
    outTex = {};
    outView = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    r = ValidateTextureDescCommon(caps_, *this, desc, true);
    if (!r.ok()) return r;

    auto obj = std::make_unique<NullTextureObj>();
    obj->info.format = desc.format;
    obj->info.type = desc.type;
    obj->info.extent = desc.extent;
    obj->info.mipLevels = desc.mipLevels;
    obj->info.arrayLayers = desc.arrayLayers;
    obj->info.sampleCount = desc.sampleCount;
    obj->info.usage = desc.usage;
    obj->initialState = ResourceState::Undefined;
    obj->isSwapChainImage = true;
    obj->debugName = "SwapChainImage";
    outTex = textures_.Allocate(id_, std::move(obj), false, true, false);

    auto vobj = std::make_unique<NullTextureViewObj>();
    vobj->texture = outTex;
    vobj->viewType = TextureViewType::Texture2D;
    vobj->format = desc.format;
    vobj->aspect = TextureAspect::All;
    vobj->baseMip = 0;
    vobj->mipCount = 1;
    vobj->baseArrayLayer = 0;
    vobj->arrayLayerCount = 1;
    vobj->debugName = "SwapChainImageView";
    outView = textureViews_.Allocate(id_, std::move(vobj), false, true, false);
    return Result::Success();
}

void NullDevice::ReleaseManagedSwapChainImage(Handle<Texture> tex, Handle<TextureView> view) {
    textureViews_.ForceReleaseHandle(view, id_);
    textures_.ForceReleaseHandle(tex, id_);
}

// ============================================================================
// Getters
// ============================================================================
Queue* NullDevice::GetQueue(QueueType type) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return FindQueueByType(type);
}

CommandList* NullDevice::GetCommandList(Handle<CommandList> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return commandLists_.Get(h, id_);
}

BindlessHeap* NullDevice::GetBindlessHeap(Handle<BindlessHeap> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return bindlessHeaps_.Get(h, id_);
}

TransientResourcePool* NullDevice::GetTransientPool(Handle<TransientResourcePool> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return transientPools_.Get(h, id_);
}

RayTracingPipeline* NullDevice::GetRayTracingPipeline(Handle<RayTracingPipeline> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return rtPipelines_.Get(h, id_);
}

ShaderBindingTable* NullDevice::GetShaderBindingTable(Handle<ShaderBindingTable> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return sbts_.Get(h, id_);
}

AccelerationStructure* NullDevice::GetAccelerationStructure(Handle<AccelerationStructure> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return accelStructs_.Get(h, id_);
}

SwapChain* NullDevice::GetSwapChain(Handle<SwapChain> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    return swapChains_.Get(h, id_);
}

// ============================================================================
// Stats
// ============================================================================
StatsSnapshot NullDevice::GetStats() const {
    StatsSnapshot s{};
    if (isShutdown_.load(std::memory_order_acquire) || !statsEnabled_) return s;
    s.enabled = true;
    s.memory.resourceBytes = statResourceBytes_.load(std::memory_order_relaxed);
    s.memory.stagingBytes = uploadManager_.GetPendingBytes();
    s.memory.readbackBytes = statReadbackBytes_.load(std::memory_order_relaxed);
    s.memory.pendingDeletes = GetTotalPendingDeletes();
    s.pipelines.cacheHits = statCacheHits_.load(std::memory_order_relaxed);
    s.pipelines.compiles = statCompiles_.load(std::memory_order_relaxed);
    s.pipelines.asyncCompiles = statAsyncCompiles_.load(std::memory_order_relaxed);
    s.pipelines.failedCompiles = statFailedCompiles_.load(std::memory_order_relaxed);
    s.pipelines.livePipelines = statLivePipelines_.load(std::memory_order_relaxed);
    s.frame.frameIndex = statFrameIndex_.load(std::memory_order_relaxed);
    s.frame.commandListsAcquired = statCmdListsAcquired_.load(std::memory_order_relaxed);
    s.frame.barriers = statBarriers_.load(std::memory_order_relaxed);
    s.frame.uploadFlushes = statUploadFlushes_.load(std::memory_order_relaxed);
    s.frame.uploadBytes = statUploadBytes_.load(std::memory_order_relaxed);
    s.frame.drawCalls = statDrawCalls_.load(std::memory_order_relaxed);
    s.frame.dispatchCalls = statDispatchCalls_.load(std::memory_order_relaxed);
    return s;
}

void NullDevice::ResetStats() {
    statCacheHits_.store(0, std::memory_order_relaxed);
    statCompiles_.store(0, std::memory_order_relaxed);
    statAsyncCompiles_.store(0, std::memory_order_relaxed);
    statFailedCompiles_.store(0, std::memory_order_relaxed);
    statCmdListsAcquired_.store(0, std::memory_order_relaxed);
    statBarriers_.store(0, std::memory_order_relaxed);
    statUploadFlushes_.store(0, std::memory_order_relaxed);
    statUploadBytes_.store(0, std::memory_order_relaxed);
    statDrawCalls_.store(0, std::memory_order_relaxed);
    statDispatchCalls_.store(0, std::memory_order_relaxed);
    // 保留 frameIndex 与 MemoryStats（4.13）
}

// ============================================================================
// Destroy 协议（5.1 逐队列水位延迟销毁）
// ============================================================================
void NullDevice::InvalidateViewsOfBuffer(Handle<Buffer> buf, const QueueWatermark* wms,
                                         uint32_t wmCount) {
    std::vector<Handle<BufferView>> toInvalidate;
    bufferViews_.ForEachAlive([&](uint32_t, Handle<BufferView> vh, NullBufferViewObj& v) {
        if (v.buffer == buf) toInvalidate.push_back(vh);
    });
    for (auto vh : toInvalidate) {
        (void)bufferViews_.MarkPendingDelete(vh, id_, wms, wmCount, true);
    }
}

void NullDevice::InvalidateViewsOfTexture(Handle<Texture> tex, const QueueWatermark* wms,
                                          uint32_t wmCount) {
    std::vector<Handle<TextureView>> toInvalidate;
    textureViews_.ForEachAlive([&](uint32_t, Handle<TextureView> vh, NullTextureViewObj& v) {
        if (v.texture == tex) toInvalidate.push_back(vh);
    });
    for (auto vh : toInvalidate) {
        (void)textureViews_.MarkPendingDelete(vh, id_, wms, wmCount, true);
    }
}

Result NullDevice::Destroy(Handle<Buffer> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    Result r = buffers_.MarkPendingDelete(h, id_, wms, wmCount, false, [&](NullBufferObj& b) {
        if (b.mapped) {
            debugLayer_.ReportMessage(Severity::Warning, "validation",
                                      "Destroying mapped Upload buffer; auto-unmapping");
            b.mapped = false;
        }
        return Result::Success();
    });
    if (r.ok()) {
        InvalidateViewsOfBuffer(h, wms, wmCount);
    }
    return r;
}

Result NullDevice::Destroy(Handle<BufferView> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return bufferViews_.MarkPendingDelete(h, id_, wms, wmCount);
}

Result NullDevice::Destroy(Handle<Texture> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    Result r = textures_.MarkPendingDelete(h, id_, wms, wmCount);
    if (r.ok()) {
        InvalidateViewsOfTexture(h, wms, wmCount);
    }
    return r;
}

Result NullDevice::Destroy(Handle<TextureView> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return textureViews_.MarkPendingDelete(h, id_, wms, wmCount);
}

Result NullDevice::Destroy(Handle<Sampler> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return samplers_.MarkPendingDelete(h, id_, wms, wmCount, false, [&](NullSamplerObj& s) {
        if (s.immutableLayoutRefs.load(std::memory_order_acquire) > 0) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Sampler still referenced by immutable BindingLayout");
        }
        return Result::Success();
    });
}

Result NullDevice::Destroy(Handle<Shader> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return shaders_.MarkPendingDelete(h, id_, wms, wmCount, false, [&](NullShaderObj& s) {
        if (s.pipelineRefs.load(std::memory_order_acquire) > 0) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Shader still referenced by live Pipeline or RayTracingPipeline");
        }
        return Result::Success();
    });
}

Result NullDevice::Destroy(Handle<PipelineLayout> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return pipelineLayouts_.MarkPendingDelete(
        h, id_, wms, wmCount, false, [&](NullPipelineLayoutObj& pl) {
            if (pl.pipelineRefs.load(std::memory_order_acquire) > 0) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "PipelineLayout still referenced by live Pipeline");
            }
            for (auto bl : pl.bindingLayouts) {
                if (auto* blObj = bindingLayouts_.Get(bl, id_)) {
                    blObj->refCount.fetch_sub(1, std::memory_order_acq_rel);
                }
            }
            return Result::Success();
        });
}

Result NullDevice::Destroy(Handle<BindingLayout> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return bindingLayouts_.MarkPendingDelete(
        h, id_, wms, wmCount, false, [&](NullBindingLayoutObj& bl) {
            if (bl.refCount.load(std::memory_order_acquire) > 0) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "BindingLayout still referenced by BindingSet or PipelineLayout");
            }
            for (const auto& item : bl.items) {
                if (item.immutableSampler) {
                    if (auto* s = samplers_.Get(item.sampler, id_)) {
                        s->immutableLayoutRefs.fetch_sub(1, std::memory_order_acq_rel);
                    }
                }
            }
            return Result::Success();
        });
}

void NullDevice::ReleasePipelineEntryRefs(NullPipelineObj& obj) {
    if (obj.refsReleased || !obj.entry) return;
    obj.refsReleased = true;
    auto& e = *obj.entry;
    if (e.refCount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        e.cancelled.store(true, std::memory_order_release);
        if (auto* pl = pipelineLayouts_.Get(e.layout, id_)) {
            pl->pipelineRefs.fetch_sub(1, std::memory_order_acq_rel);
        }
        for (auto sh : e.shaders) {
            if (auto* s = shaders_.Get(sh, id_)) {
                s->pipelineRefs.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        auto it = pipelineCache_.find(e.key);
        if (it != pipelineCache_.end() && it->second.get() == &e) {
            pipelineCache_.erase(it);
        }
    }
}

Result NullDevice::Destroy(Handle<Pipeline> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return pipelines_.MarkPendingDelete(h, id_, wms, wmCount, false, [&](NullPipelineObj& p) {
        ReleasePipelineEntryRefs(p);
        if (statsEnabled_) {
            statLivePipelines_.fetch_sub(1, std::memory_order_relaxed);
        }
        return Result::Success();
    });
}

Result NullDevice::Destroy(Handle<BindingSet> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return bindingSets_.MarkPendingDelete(h, id_, wms, wmCount, false, [&](NullBindingSetObj& bs) {
        if (auto* bl = bindingLayouts_.Get(bs.layout, id_)) {
            bl->refCount.fetch_sub(1, std::memory_order_acq_rel);
        }
        return Result::Success();
    });
}

Result NullDevice::Destroy(Handle<QueryPool> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return queryPools_.MarkPendingDelete(h, id_, wms, wmCount);
}

Result NullDevice::Destroy(Handle<CommandList> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return commandLists_.MarkPendingDelete(
        h, id_, wms, wmCount, false, [&](NullCommandList& cl) {
            if (cl.GetState() == CommandListState::Recording ||
                cl.GetState() == CommandListState::InsideRenderPass) {
                debugLayer_.ReportMessage(Severity::Warning, "validation",
                                          "Destroying CommandList in Recording state");
                cl.MarkInvalid();
            }
            return Result::Success();
        });
}

Result NullDevice::Destroy(Handle<SwapChain> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return swapChains_.MarkPendingDelete(h, id_, wms, wmCount);
}

Result NullDevice::Destroy(Handle<BindlessHeap> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return bindlessHeaps_.MarkPendingDelete(h, id_, wms, wmCount);
}

Result NullDevice::Destroy(Handle<TransientResourcePool> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return transientPools_.MarkPendingDelete(
        h, id_, wms, wmCount, false, [&](NullTransientResourcePool& pool) {
            pool.ForceFinalizeOnDestroy();
            hasActiveTransientPool_.store(false, std::memory_order_release);
            return Result::Success();
        });
}

Result NullDevice::Destroy(Handle<AccelerationStructure> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return accelStructs_.MarkPendingDelete(h, id_, wms, wmCount);
}

Result NullDevice::Destroy(Handle<RayTracingPipeline> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return rtPipelines_.MarkPendingDelete(
        h, id_, wms, wmCount, false, [&](NullRayTracingPipelineObj& rt) {
            if (rt.sbtRefs.load(std::memory_order_acquire) > 0) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "RayTracingPipeline still referenced by live ShaderBindingTable");
            }
            if (auto* pl = pipelineLayouts_.Get(rt.layout, id_)) {
                pl->pipelineRefs.fetch_sub(1, std::memory_order_acq_rel);
            }
            for (const auto& g : rt.groups) {
                auto dec = [&](Handle<Shader> sh) {
                    if (auto* s = shaders_.Get(sh, id_)) {
                        s->pipelineRefs.fetch_sub(1, std::memory_order_acq_rel);
                    }
                };
                dec(g.shader);
                dec(g.closestHit);
                dec(g.anyHit);
                dec(g.intersection);
            }
            return Result::Success();
        });
}

Result NullDevice::Destroy(Handle<ShaderBindingTable> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    return sbts_.MarkPendingDelete(
        h, id_, wms, wmCount, false, [&](NullShaderBindingTableObj& sbt) {
            if (auto* rt = rtPipelines_.Get(sbt.pipeline, id_)) {
                rt->sbtRefs.fetch_sub(1, std::memory_order_acq_rel);
            }
            ReleaseSbtBuffer(sbt.internalBuffer);
            return Result::Success();
        });
}

void NullDevice::CollectGarbage() {
    if (isShutdown_.load(std::memory_order_acquire)) return;
    buffers_.CollectGarbage();
    bufferViews_.CollectGarbage();
    textures_.CollectGarbage();
    textureViews_.CollectGarbage();
    samplers_.CollectGarbage();
    shaders_.CollectGarbage();
    bindingLayouts_.CollectGarbage();
    pipelineLayouts_.CollectGarbage();
    pipelines_.CollectGarbage();
    bindingSets_.CollectGarbage();
    queryPools_.CollectGarbage();
    commandLists_.CollectGarbage();
    swapChains_.CollectGarbage();
    bindlessHeaps_.ForEachAlive([](uint32_t, Handle<BindlessHeap>, NullBindlessHeap& heap) {
        heap.ReclaimPending();
    });
    bindlessHeaps_.CollectGarbage();
    transientPools_.CollectGarbage();
    accelStructs_.CollectGarbage();
    rtPipelines_.CollectGarbage();
    sbts_.CollectGarbage();
}

size_t NullDevice::GetTotalPendingDeletes() const {
    return buffers_.PendingDeleteCount() + bufferViews_.PendingDeleteCount() +
           textures_.PendingDeleteCount() + textureViews_.PendingDeleteCount() +
           samplers_.PendingDeleteCount() + shaders_.PendingDeleteCount() +
           bindingLayouts_.PendingDeleteCount() + pipelineLayouts_.PendingDeleteCount() +
           pipelines_.PendingDeleteCount() + bindingSets_.PendingDeleteCount() +
           queryPools_.PendingDeleteCount() + commandLists_.PendingDeleteCount() +
           swapChains_.PendingDeleteCount() + bindlessHeaps_.PendingDeleteCount() +
           transientPools_.PendingDeleteCount() + accelStructs_.PendingDeleteCount() +
           rtPipelines_.PendingDeleteCount() + sbts_.PendingDeleteCount();
}

Result NullDevice::WaitIdle() {
    if (isShutdown_.load(std::memory_order_acquire)) {
        return Result::Failure(ErrorCode::InvalidState, "Device already shut down");
    }
    for (auto& q : queues_) {
        (void)q->WaitIdle();
    }
    CollectGarbage();
    return Result::Success();
}

Result NullDevice::Shutdown() {
    bool expected = false;
    if (!isShutdown_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return Result::Success();  // 幂等（4.0 & C-28）
    }
    commandLists_.ForEachAlive([&](uint32_t, Handle<CommandList>, NullCommandList& cl) {
        if (cl.GetState() == CommandListState::Recording ||
            cl.GetState() == CommandListState::InsideRenderPass) {
            debugLayer_.ReportMessage(Severity::Warning, "validation",
                                      "CommandList still Recording during Shutdown");
            cl.MarkInvalid();
        }
    });
    for (auto& q : queues_) {
        q->GetNullFence().SetCompleted(q->GetLastSubmittedValue());
    }
    // 清理全部对象池（按依赖顺序）
    sbts_.ClearAll();
    rtPipelines_.ClearAll();
    accelStructs_.ClearAll();
    transientPools_.ClearAll();
    bindlessHeaps_.ClearAll();
    swapChains_.ClearAll();
    commandLists_.ClearAll();
    queryPools_.ClearAll();
    bindingSets_.ClearAll();
    pipelines_.ClearAll();
    pipelineLayouts_.ClearAll();
    bindingLayouts_.ClearAll();
    shaders_.ClearAll();
    samplers_.ClearAll();
    textureViews_.ClearAll();
    textures_.ClearAll();
    bufferViews_.ClearAll();
    buffers_.ClearAll();
    {
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        pipelineCache_.clear();
    }
    return Result::Success();
}

NativeHandle NullDevice::GetNativeHandle(NativeTypeTag tag) {
    NativeHandle nh{};
    nh.type = tag;
    nh.handle = nullptr;  // Null 后端无原生对象
    return nh;
}

Result NullDevice::QueryExtension(const char* name, uint32_t /*version*/, void** out) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!name || !out) return Result::Failure(ErrorCode::InvalidArgument);
    *out = nullptr;
    return Result::Failure(ErrorCode::Unsupported, "No extensions in Null backend");
}

Result NullDevice::WrapNativeTexture(const NativeTextureImportDesc& desc, Handle<Texture>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!desc.native.handle) {
        return Result::Failure(ErrorCode::InvalidArgument, "Native texture handle is null");
    }
    if (desc.native.type != NativeTypeTag::VulkanImage &&
        desc.native.type != NativeTypeTag::D3D12Resource &&
        desc.native.type != NativeTypeTag::MetalTexture) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid NativeTypeTag for texture");
    }
    TextureDesc td{};
    td.type = desc.type;
    td.format = desc.format;
    td.extent = desc.extent;
    td.mipLevels = desc.mipLevels;
    td.arrayLayers = desc.arrayLayers;
    td.sampleCount = desc.sampleCount;
    td.usage = desc.usage;
    td.initialState = ResourceState::Undefined;
    td.sharing = desc.sharing;
    r = ValidateTextureDescCommon(caps_, *this, td, false);
    if (!r.ok()) return r;

    auto obj = std::make_unique<NullTextureObj>();
    obj->info.format = desc.format;
    obj->info.type = desc.type;
    obj->info.extent = desc.extent;
    obj->info.mipLevels = desc.mipLevels;
    obj->info.arrayLayers = desc.arrayLayers;
    obj->info.sampleCount = desc.sampleCount;
    obj->info.usage = desc.usage;
    obj->initialState = desc.initialState;
    obj->sharing = desc.sharing;
    obj->transferOwnership = desc.transferOwnership;
    if (desc.debugName) obj->debugName = desc.debugName;
    out = textures_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 测试观测钩子
// ============================================================================
void SetAutoCompleteSubmissions(Device& device, bool enabled) {
    if (auto* d = dynamic_cast<NullDevice*>(&device)) d->SetAutoComplete(enabled);
}

void AdvanceQueueCompleted(Device& device, QueueType queueType, FenceValue completedValue) {
    if (auto* d = dynamic_cast<NullDevice*>(&device)) {
        if (auto* q = d->FindQueueByType(queueType)) {
            q->GetNullFence().SetCompleted(completedValue);
        }
    }
}

void InjectDeviceLost(Device& device, ErrorCode fatalCode) {
    if (auto* d = dynamic_cast<NullDevice*>(&device)) {
        d->SetFatalError(fatalCode, "Injected fatal error");
    }
}

void InjectNextSubmitFailure(Device& device, bool fail) {
    if (auto* d = dynamic_cast<NullDevice*>(&device)) {
        d->SetInjectNextSubmitFail(fail);
    }
}

std::vector<EmittedBarrier> GetLastSubmitBarriers(const Device& device) {
    if (auto* d = dynamic_cast<const NullDevice*>(&device)) {
        return d->GetLastSubmitBarriers();
    }
    return {};
}

std::vector<std::byte> ReadNullBufferBytes(const Device& device, Handle<Buffer> buffer) {
    if (auto* d = dynamic_cast<const NullDevice*>(&device)) {
        if (auto* b = d->buffers_.Get(buffer, d->GetId())) {
            return b->data;
        }
    }
    return {};
}

std::vector<std::byte> ReadNullTextureBytes(const Device& device, Handle<Texture> texture) {
    if (auto* d = dynamic_cast<const NullDevice*>(&device)) {
        if (auto* t = d->textures_.Get(texture, d->GetId())) {
            return t->data;
        }
    }
    return {};
}

size_t GetPendingDeleteCount(const Device& device) {
    if (auto* d = dynamic_cast<const NullDevice*>(&device)) {
        return d->GetTotalPendingDeletes();
    }
    return 0;
}

size_t GetRecordedIrCommandCount(const CommandList& list) {
    if (auto* cl = dynamic_cast<const NullCommandList*>(&list)) {
        return cl->GetCommands().size();
    }
    return 0;
}

DynamicStateSnapshot GetCommandListDynamicState(const CommandList& list) {
    if (auto* cl = dynamic_cast<const NullCommandList*>(&list)) {
        return cl->GetDynamicState();
    }
    return {};
}

Result EnumerateNullAdapters(std::span<AdapterInfo> out, uint32_t* outCount) {
    if (!outCount) return Result::Failure(ErrorCode::InvalidArgument, "outCount is null");
    AdapterInfo info{};
    info.adapterIndex = 0;
    info.backend = BackendType::Null;
    info.type = AdapterType::VirtualGpu;
    info.name = "RHI Null Contract-Verification Adapter";
    info.dedicatedMemoryBytes = 8ull * 1024ull * 1024ull * 1024ull;
    info.apiVersion = 100;
    info.supportsPresent = true;
    info.capsPreview = GetActiveNullCaps();

    if (out.empty()) {
        *outCount = 1;
        return Result::Success();
    }
    if (*outCount < 1 || out.size() < 1) {
        return Result::Failure(ErrorCode::InvalidArgument, "AdapterInfo output buffer too small");
    }
    out[0] = info;
    *outCount = 1;
    return Result::Success();
}

Result CreateNullDevice(const DeviceDesc& desc, std::unique_ptr<Device>& out) {
    out.reset();
    AdapterInfo adapter{};
    uint32_t count = 1;
    Result r = EnumerateNullAdapters(std::span<AdapterInfo>(&adapter, 1), &count);
    if (!r.ok()) return r;
    if (desc.adapterIndex >= count) {
        return Result::Failure(ErrorCode::InvalidArgument, "adapterIndex out of range");
    }
    r = ValidateCapsCompleteness(adapter.capsPreview);
    if (!r.ok()) return r;
    if (desc.framesInFlight == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "framesInFlight must be >= 1");
    }
    if (desc.framesInFlight > adapter.capsPreview.maxFramesInFlight) {
        return Result::Failure(ErrorCode::Unsupported,
                               "framesInFlight exceeds Caps.maxFramesInFlight");
    }
    if (desc.requestedQueues.size() > kMaxQueues) {
        return Result::Failure(ErrorCode::Unsupported, "requestedQueues exceeds kMaxQueues");
    }
    std::set<QueueType> seen;
    for (QueueType qt : desc.requestedQueues) {
        if (!seen.insert(qt).second) {
            return Result::Failure(ErrorCode::InvalidArgument, "Duplicate QueueType in requestedQueues");
        }
        if (qt == QueueType::Copy && !adapter.capsPreview.copyQueue) {
            return Result::Failure(ErrorCode::Unsupported, "Copy queue not supported by Caps");
        }
        if (qt == QueueType::Compute && !adapter.capsPreview.computeQueue) {
            return Result::Failure(ErrorCode::Unsupported, "Compute queue not supported by Caps");
        }
    }
    DeviceId newId = g_nextDeviceId.fetch_add(1, std::memory_order_acq_rel);
    out = std::make_unique<NullDevice>(newId, adapter, desc);
    return Result::Success();
}

}  // namespace null_backend
}  // namespace rhi
