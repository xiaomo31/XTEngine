#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace rhi {

// ============================================================================
// 1.3 & 3.2 基本标识符与句柄
// ============================================================================
using DeviceId = uint32_t;
using FenceValue = uint64_t;

// 容量哨兵：用于 Caps 中"无额外限制"的字段；0 一律表示不支持或后端未填充
constexpr uint32_t kUnlimited = 0xFFFFFFFFu;
constexpr uint32_t kMaxQueues = 4;

template <typename T>
struct Handle {
    uint32_t index = 0;       // 0 表示无效
    uint32_t generation = 0;  // 槽位代际
    DeviceId deviceId = 0;    // 0 表示未绑定设备；由创建接口填写

    bool IsValid() const { return index != 0; }

    friend bool operator==(Handle a, Handle b) {
        return a.index == b.index && a.generation == b.generation &&
               a.deviceId == b.deviceId;
    }
    friend bool operator!=(Handle a, Handle b) { return !(a == b); }
};

// 前置声明句柄标签类型
struct Buffer;
struct BufferView;
struct Texture;
struct TextureView;
struct Sampler;
struct Shader;
struct PipelineLayout;
struct BindingLayout;
struct Pipeline;
struct BindingSet;
struct QueryPool;
class CommandList;
class SwapChain;
class BindlessHeap;
class TransientResourcePool;
class AccelerationStructure;
class RayTracingPipeline;
class ShaderBindingTable;
class Device;
class Queue;
class Fence;
class UploadManager;
class ReadbackManager;
class DebugLayer;

// ============================================================================
// 4.1 错误码与 Result
// ============================================================================
enum class ErrorCode : uint32_t {
    Ok = 0,
    InvalidArgument,      // 描述不合法、必填字段缺失、尺寸越界
    InvalidHandle,        // index == 0 或槽位从未分配
    StaleHandle,          // 代际不匹配（已销毁或槽位被复用）
    ForeignHandle,        // 句柄属于其他 Device
    InvalidState,         // 状态机不允许当前操作（如未 End 就 Submit）
    OutOfMemory,
    Unsupported,          // 当前后端或 Caps 不支持
    DeviceLost,
    ValidationFailed,     // 契约违规、布局不匹配、Debug 层拦截
    NotReady,             // 资源尚不可用（回读未完成、上传未提交）
    Timeout,
    ShaderCompileFailed,
    AlreadyInUse,         // 对象被占用（如 CommandList 仍在录制中）
    SwapChainOutOfDate,   // 交换链失效（窗口尺寸/表面变化），需 Resize 后重建
    InternalError,        // 后端内部不可恢复错误；与 DeviceLost 同属致命错误
};

struct Result {
    ErrorCode code = ErrorCode::Ok;
    std::string message;  // 仅在错误路径分配；成功时为空

    bool ok() const { return code == ErrorCode::Ok; }
    explicit operator bool() const { return ok(); }

    static Result Success() { return {}; }
    static Result Failure(ErrorCode c, std::string msg = {}) {
        return Result{c, std::move(msg)};
    }
};

// ============================================================================
// 4.0 & 4.1 通用枚举与位标志辅助
// ============================================================================
template <typename E>
struct EnableBitmaskOperators : std::false_type {};

template <typename E>
constexpr std::enable_if_t<EnableBitmaskOperators<E>::value, E> operator|(E a, E b) {
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(a) | static_cast<U>(b));
}

template <typename E>
constexpr std::enable_if_t<EnableBitmaskOperators<E>::value, E> operator&(E a, E b) {
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(a) & static_cast<U>(b));
}

template <typename E>
constexpr std::enable_if_t<EnableBitmaskOperators<E>::value, E> operator~(E a) {
    using U = std::underlying_type_t<E>;
    return static_cast<E>(~static_cast<U>(a));
}

template <typename E>
constexpr std::enable_if_t<EnableBitmaskOperators<E>::value, E&> operator|=(E& a, E b) {
    a = a | b;
    return a;
}

template <typename E>
constexpr std::enable_if_t<EnableBitmaskOperators<E>::value, bool> Has(E set, E need) {
    using U = std::underlying_type_t<E>;
    return (static_cast<U>(set) & static_cast<U>(need)) == static_cast<U>(need);
}

template <typename E>
constexpr std::enable_if_t<EnableBitmaskOperators<E>::value, bool> HasAny(E set, E mask) {
    using U = std::underlying_type_t<E>;
    return (static_cast<U>(set) & static_cast<U>(mask)) != 0;
}

enum class BackendType : uint32_t { Auto, Vulkan, D3D12, Metal, Null };
enum class AdapterType : uint32_t { DiscreteGpu, IntegratedGpu, VirtualGpu, Software, Other };
enum class AutomaticBarrierMode : uint32_t { Inherit, Enabled, Disabled };
enum class QueueType : uint32_t { Graphics, Compute, Copy };

// 单阶段标识：用于 ShaderDesc::stage 等"只允许一个阶段"的场景
enum class ShaderStage : uint32_t {
    Vertex = 0,
    Fragment = 1,
    Compute = 2,
    RayGen = 3,
    Miss = 4,
    ClosestHit = 5,
    AnyHit = 6,
    Intersection = 7,
    Callable = 8,
    Task = 9,
    Mesh = 10,
};

// 位掩码：用于绑定可见性等"可组合"场景；禁止与 ShaderStage 互相赋值
enum class ShaderStageFlags : uint32_t {
    None          = 0,
    Vertex        = 1u << 0,
    Fragment      = 1u << 1,
    Compute       = 1u << 2,
    RayGen        = 1u << 3,
    Miss          = 1u << 4,
    ClosestHit    = 1u << 5,
    AnyHit        = 1u << 6,
    Intersection  = 1u << 7,
    Callable      = 1u << 8,
    Task          = 1u << 9,
    Mesh          = 1u << 10,
    AllGraphics   = (1u << 0) | (1u << 1) | (1u << 9) | (1u << 10),
    AllRayTracing = (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8),
};
template <> struct EnableBitmaskOperators<ShaderStageFlags> : std::true_type {};

enum class ShaderLanguage : uint32_t { Unknown = 0, SPIRV, DXIL, MSL };

enum class FormatSupport : uint32_t {
    None            = 0,
    Sampled         = 1u << 0,
    Storage         = 1u << 1,
    ColorAttachment = 1u << 2,
    DepthStencil    = 1u << 3,
    CopySrc         = 1u << 4,
    CopyDst         = 1u << 5,
};
template <> struct EnableBitmaskOperators<FormatSupport> : std::true_type {};

enum class Format : uint16_t {
    Undefined,
    R8Unorm, R8Snorm, R8Uint, R8Sint,
    R16Unorm, R16Float, R16Uint, R16Sint,
    R32Float, R32Uint, R32Sint,
    RG8Unorm, RG16Float, RG32Float, RG32Uint,
    RGB32Float, RGB32Uint, RGB32Sint,
    RGBA8Unorm, RGBA8UnormSrgb, RGBA8Uint, RGBA8Sint,
    BGRA8Unorm, BGRA8UnormSrgb,
    RGBA16Float, RGBA32Float,
    R11G11B10Float,
    D16Unorm, D24UnormS8Uint, D32Float, D32FloatS8Uint,
    // 压缩格式（含 M20 硬件 sRGB 变体）
    BC1Unorm, BC3Unorm, BC4Unorm, BC5Unorm, BC6HUFloat, BC7Unorm, BC7UnormSrgb,
    ASTC4x4Unorm, ASTC4x4UnormSrgb, ASTC6x6Unorm, ASTC6x6UnormSrgb, ASTC8x8Unorm, ASTC8x8UnormSrgb,
    ETC2RGB8Unorm, ETC2RGBA8Unorm, EACR11Unorm, EACRG11Unorm,
};

enum class IndexFormat : uint32_t { UInt16, UInt32 };

struct Extent2D {
    uint32_t width = 0;
    uint32_t height = 0;
    friend bool operator==(Extent2D a, Extent2D b) {
        return a.width == b.width && a.height == b.height;
    }
    friend bool operator!=(Extent2D a, Extent2D b) { return !(a == b); }
};

struct Extent3D {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 1;
    friend bool operator==(Extent3D a, Extent3D b) {
        return a.width == b.width && a.height == b.height && a.depth == b.depth;
    }
    friend bool operator!=(Extent3D a, Extent3D b) { return !(a == b); }
};

struct Offset3D {
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;
    friend bool operator==(Offset3D a, Offset3D b) {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    }
    friend bool operator!=(Offset3D a, Offset3D b) { return !(a == b); }
};

struct FormatInfo {
    uint32_t bytesPerBlock = 0;
    Extent2D blockExtent{1, 1};
    bool compressed = false;
    bool depth = false;
    bool stencil = false;
    bool srgb = false;
};

struct Rect {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    friend bool operator==(Rect a, Rect b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }
    friend bool operator!=(Rect a, Rect b) { return !(a == b); }
};

struct Viewport {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float minDepth = 0.0f;
    float maxDepth = 1.0f;
    friend bool operator==(Viewport a, Viewport b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height &&
               a.minDepth == b.minDepth && a.maxDepth == b.maxDepth;
    }
    friend bool operator!=(Viewport a, Viewport b) { return !(a == b); }
};

struct Color {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
};

struct ClearValue {
    enum class Kind : uint32_t { Color, DepthStencil } kind = Kind::Color;
    Color color{};
    float depth = 1.0f;
    uint8_t stencil = 0;
};

enum class BufferUsage : uint32_t {
    None                       = 0,
    Vertex                     = 1u << 0,
    Index                      = 1u << 1,
    Uniform                    = 1u << 2,
    Storage                    = 1u << 3,
    Indirect                   = 1u << 4,
    CopySrc                    = 1u << 5,
    CopyDst                    = 1u << 6,
    AccelerationStructureInput = 1u << 7,
    DeviceAddress              = 1u << 8,
};
template <> struct EnableBitmaskOperators<BufferUsage> : std::true_type {};

enum class TextureUsage : uint32_t {
    None            = 0,
    Sampled         = 1u << 0,
    Storage         = 1u << 1,
    ColorAttachment = 1u << 2,
    DepthStencil    = 1u << 3,
    CopySrc         = 1u << 4,
    CopyDst         = 1u << 5,
    Present         = 1u << 6,
};
template <> struct EnableBitmaskOperators<TextureUsage> : std::true_type {};

enum class TextureType : uint32_t { Texture1D, Texture2D, Texture3D, Cube };
enum class TextureViewType : uint32_t {
    Texture1D, Texture1DArray, Texture2D, Texture2DArray, Texture3D, Cube, CubeArray,
};
enum class TextureAspect : uint32_t { All, DepthOnly, StencilOnly };

enum class MemoryType : uint32_t {
    GpuOnly,
    Upload,
    Readback,
};

enum class ResourceState : uint32_t {
    Undefined,
    Common,
    VertexBuffer,
    IndexBuffer,
    ConstantBuffer,
    ShaderRead,
    StorageRead,
    StorageWrite,
    StorageReadWrite,
    RenderTarget,
    DepthRead,
    DepthWrite,
    DepthReadWrite,
    ResolveSrc,
    ResolveDst,
    CopySrc,
    CopyDst,
    IndirectArgument,
    AccelerationStructureWrite,
    AccelerationStructureRead,
    Present,
};

enum class SharingMode : uint32_t { Exclusive, Concurrent };

// 值语义提交凭据（4.4）
struct SubmissionToken {
    DeviceId deviceId = 0;
    uint32_t queueId = 0;
    FenceValue value = 0;

    bool IsValid() const { return deviceId != 0 && queueId != 0 && value != 0; }
    friend bool operator==(const SubmissionToken& a, const SubmissionToken& b) {
        return a.deviceId == b.deviceId && a.queueId == b.queueId && a.value == b.value;
    }
    friend bool operator!=(const SubmissionToken& a, const SubmissionToken& b) {
        return !(a == b);
    }
};

}  // namespace rhi
