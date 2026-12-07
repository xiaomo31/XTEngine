#include "vk_convert.h"

#include "engine/rhi/core/format_info.h"

namespace rhi::vulkan_backend {

Result VkResultToRhi(VkResult vr, const char* context) {
    if (vr == VK_SUCCESS) return Result::Success();
    std::string msg = context ? std::string(context) + " (VkResult=" + std::to_string(vr) + ")"
                              : ("VkResult=" + std::to_string(vr));
    switch (vr) {
        case VK_NOT_READY:
            return Result::Failure(ErrorCode::NotReady, std::move(msg));
        case VK_TIMEOUT:
            return Result::Failure(ErrorCode::Timeout, std::move(msg));
        case VK_ERROR_OUT_OF_HOST_MEMORY:
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return Result::Failure(ErrorCode::OutOfMemory, std::move(msg));
        case VK_ERROR_DEVICE_LOST:
            return Result::Failure(ErrorCode::DeviceLost, std::move(msg));
        case VK_ERROR_OUT_OF_DATE_KHR:
        case VK_SUBOPTIMAL_KHR:
            return Result::Failure(ErrorCode::SwapChainOutOfDate, std::move(msg));
        case VK_ERROR_FORMAT_NOT_SUPPORTED:
        case VK_ERROR_FEATURE_NOT_PRESENT:
        case VK_ERROR_EXTENSION_NOT_PRESENT:
            return Result::Failure(ErrorCode::Unsupported, std::move(msg));
        default:
            return Result::Failure(ErrorCode::InternalError, std::move(msg));
    }
}

VkFormat ToVkFormat(Format fmt) {
    switch (fmt) {
        case Format::Undefined: return VK_FORMAT_UNDEFINED;
        case Format::R8Unorm: return VK_FORMAT_R8_UNORM;
        case Format::R8Snorm: return VK_FORMAT_R8_SNORM;
        case Format::R8Uint: return VK_FORMAT_R8_UINT;
        case Format::R8Sint: return VK_FORMAT_R8_SINT;
        case Format::R16Unorm: return VK_FORMAT_R16_UNORM;
        case Format::R16Float: return VK_FORMAT_R16_SFLOAT;
        case Format::R16Uint: return VK_FORMAT_R16_UINT;
        case Format::R16Sint: return VK_FORMAT_R16_SINT;
        case Format::R32Float: return VK_FORMAT_R32_SFLOAT;
        case Format::R32Uint: return VK_FORMAT_R32_UINT;
        case Format::R32Sint: return VK_FORMAT_R32_SINT;
        case Format::RG8Unorm: return VK_FORMAT_R8G8_UNORM;
        case Format::RG16Float: return VK_FORMAT_R16G16_SFLOAT;
        case Format::RG32Float: return VK_FORMAT_R32G32_SFLOAT;
        case Format::RG32Uint: return VK_FORMAT_R32G32_UINT;
        case Format::RGB32Float: return VK_FORMAT_R32G32B32_SFLOAT;
        case Format::RGB32Uint: return VK_FORMAT_R32G32B32_UINT;
        case Format::RGB32Sint: return VK_FORMAT_R32G32B32_SINT;
        case Format::RGBA8Unorm: return VK_FORMAT_R8G8B8A8_UNORM;
        case Format::RGBA8UnormSrgb: return VK_FORMAT_R8G8B8A8_SRGB;
        case Format::RGBA8Uint: return VK_FORMAT_R8G8B8A8_UINT;
        case Format::RGBA8Sint: return VK_FORMAT_R8G8B8A8_SINT;
        case Format::BGRA8Unorm: return VK_FORMAT_B8G8R8A8_UNORM;
        case Format::BGRA8UnormSrgb: return VK_FORMAT_B8G8R8A8_SRGB;
        case Format::RGBA16Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case Format::RGBA32Float: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case Format::R11G11B10Float: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        case Format::D16Unorm: return VK_FORMAT_D16_UNORM;
        case Format::D24UnormS8Uint: return VK_FORMAT_D24_UNORM_S8_UINT;
        case Format::D32Float: return VK_FORMAT_D32_SFLOAT;
        case Format::D32FloatS8Uint: return VK_FORMAT_D32_SFLOAT_S8_UINT;
        case Format::BC1Unorm: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case Format::BC3Unorm: return VK_FORMAT_BC3_UNORM_BLOCK;
        case Format::BC4Unorm: return VK_FORMAT_BC4_UNORM_BLOCK;
        case Format::BC5Unorm: return VK_FORMAT_BC5_UNORM_BLOCK;
        case Format::BC6HUFloat: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
        case Format::BC7Unorm: return VK_FORMAT_BC7_UNORM_BLOCK;
        case Format::BC7UnormSrgb: return VK_FORMAT_BC7_SRGB_BLOCK;
        case Format::ASTC4x4Unorm: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        case Format::ASTC4x4UnormSrgb: return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
        case Format::ASTC6x6Unorm: return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
        case Format::ASTC6x6UnormSrgb: return VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
        case Format::ASTC8x8Unorm: return VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
        case Format::ASTC8x8UnormSrgb: return VK_FORMAT_ASTC_8x8_SRGB_BLOCK;
        case Format::ETC2RGB8Unorm: return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
        case Format::ETC2RGBA8Unorm: return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
        case Format::EACR11Unorm: return VK_FORMAT_EAC_R11_UNORM_BLOCK;
        case Format::EACRG11Unorm: return VK_FORMAT_EAC_R11G11_UNORM_BLOCK;
    }
    return VK_FORMAT_UNDEFINED;
}

VkImageType ToVkImageType(TextureType type) {
    switch (type) {
        case TextureType::Texture1D: return VK_IMAGE_TYPE_1D;
        case TextureType::Texture2D:
        case TextureType::Cube: return VK_IMAGE_TYPE_2D;
        case TextureType::Texture3D: return VK_IMAGE_TYPE_3D;
    }
    return VK_IMAGE_TYPE_2D;
}

VkImageViewType ToVkImageViewType(TextureViewType type) {
    switch (type) {
        case TextureViewType::Texture1D: return VK_IMAGE_VIEW_TYPE_1D;
        case TextureViewType::Texture1DArray: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        case TextureViewType::Texture2D: return VK_IMAGE_VIEW_TYPE_2D;
        case TextureViewType::Texture2DArray: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        case TextureViewType::Texture3D: return VK_IMAGE_VIEW_TYPE_3D;
        case TextureViewType::Cube: return VK_IMAGE_VIEW_TYPE_CUBE;
        case TextureViewType::CubeArray: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    }
    return VK_IMAGE_VIEW_TYPE_2D;
}

VkFlags ToVkImageAspect(Format fmt, TextureAspect aspect) {
    FormatInfo fi = GetStaticFormatInfo(fmt, TextureAspect::All);
    if (!fi.depth && !fi.stencil) return VK_IMAGE_ASPECT_COLOR_BIT;
    if (aspect == TextureAspect::DepthOnly) return VK_IMAGE_ASPECT_DEPTH_BIT;
    if (aspect == TextureAspect::StencilOnly) return VK_IMAGE_ASPECT_STENCIL_BIT;
    VkFlags mask = 0;
    if (fi.depth) mask |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (fi.stencil) mask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    return mask;
}

VkFlags ToVkBufferUsage(BufferUsage usage) {
    VkFlags out = 0;
    if (Has(usage, BufferUsage::Vertex)) out |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (Has(usage, BufferUsage::Index)) out |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (Has(usage, BufferUsage::Uniform)) out |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (Has(usage, BufferUsage::Storage)) {
        out |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
               VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    }
    if (Has(usage, BufferUsage::Indirect)) out |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (Has(usage, BufferUsage::CopySrc)) out |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (Has(usage, BufferUsage::CopyDst)) out |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (Has(usage, BufferUsage::DeviceAddress)) out |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (Has(usage, BufferUsage::AccelerationStructureInput)) {
        out |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    return out;
}

VkFlags ToVkImageUsage(TextureUsage usage) {
    VkFlags out = 0;
    if (Has(usage, TextureUsage::Sampled)) out |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (Has(usage, TextureUsage::Storage)) out |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (Has(usage, TextureUsage::ColorAttachment)) out |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (Has(usage, TextureUsage::DepthStencil)) out |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (Has(usage, TextureUsage::CopySrc)) out |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (Has(usage, TextureUsage::CopyDst)) out |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return out;
}

VkShaderStageFlagBits ToVkShaderStage(ShaderStage stage) {
    switch (stage) {
        case ShaderStage::Vertex: return VK_SHADER_STAGE_VERTEX_BIT;
        case ShaderStage::Fragment: return VK_SHADER_STAGE_FRAGMENT_BIT;
        case ShaderStage::Compute: return VK_SHADER_STAGE_COMPUTE_BIT;
        case ShaderStage::RayGen: return VK_SHADER_STAGE_RAYGEN_BIT_KHR;
        case ShaderStage::Miss: return VK_SHADER_STAGE_MISS_BIT_KHR;
        case ShaderStage::ClosestHit: return VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
        case ShaderStage::AnyHit: return VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
        case ShaderStage::Intersection: return VK_SHADER_STAGE_INTERSECTION_BIT_KHR;
        case ShaderStage::Callable: return VK_SHADER_STAGE_CALLABLE_BIT_KHR;
        case ShaderStage::Task: return VK_SHADER_STAGE_TASK_BIT_EXT;
        case ShaderStage::Mesh: return VK_SHADER_STAGE_MESH_BIT_EXT;
    }
    return VK_SHADER_STAGE_VERTEX_BIT;
}

VkFlags ToVkShaderStageFlags(ShaderStageFlags flags, const Caps& caps) {
    if (flags == ShaderStageFlags::None) {
        VkFlags all = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        if (caps.computeShader) all |= VK_SHADER_STAGE_COMPUTE_BIT;
        if (caps.meshShader) all |= VK_SHADER_STAGE_MESH_BIT_EXT;
        if (caps.taskShader) all |= VK_SHADER_STAGE_TASK_BIT_EXT;
        if (caps.rayTracing) {
            all |= VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |
                   VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR |
                   VK_SHADER_STAGE_INTERSECTION_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR;
        }
        return all;
    }
    VkFlags out = 0;
    if (Has(flags, ShaderStageFlags::Vertex)) out |= VK_SHADER_STAGE_VERTEX_BIT;
    if (Has(flags, ShaderStageFlags::Fragment)) out |= VK_SHADER_STAGE_FRAGMENT_BIT;
    if (Has(flags, ShaderStageFlags::Compute) && caps.computeShader) out |= VK_SHADER_STAGE_COMPUTE_BIT;
    if (Has(flags, ShaderStageFlags::Mesh) && caps.meshShader) out |= VK_SHADER_STAGE_MESH_BIT_EXT;
    if (Has(flags, ShaderStageFlags::Task) && caps.taskShader) out |= VK_SHADER_STAGE_TASK_BIT_EXT;
    if (caps.rayTracing) {
        if (Has(flags, ShaderStageFlags::RayGen)) out |= VK_SHADER_STAGE_RAYGEN_BIT_KHR;
        if (Has(flags, ShaderStageFlags::Miss)) out |= VK_SHADER_STAGE_MISS_BIT_KHR;
        if (Has(flags, ShaderStageFlags::ClosestHit)) out |= VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
        if (Has(flags, ShaderStageFlags::AnyHit)) out |= VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
        if (Has(flags, ShaderStageFlags::Intersection)) out |= VK_SHADER_STAGE_INTERSECTION_BIT_KHR;
        if (Has(flags, ShaderStageFlags::Callable)) out |= VK_SHADER_STAGE_CALLABLE_BIT_KHR;
    }
    return out;
}

VkDescriptorType ToVkDescriptorType(BindingType type) {
    switch (type) {
        case BindingType::UniformBuffer: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        case BindingType::ReadOnlyStorageBuffer:
        case BindingType::StorageBuffer: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        case BindingType::SampledTexture: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        case BindingType::StorageTexture: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        case BindingType::Sampler: return VK_DESCRIPTOR_TYPE_SAMPLER;
        case BindingType::CombinedTextureSampler: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        case BindingType::AccelerationStructure: return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        case BindingType::BindlessTable: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    }
    return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
}

VkFilter ToVkFilter(Filter f) { return f == Filter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR; }
VkSamplerMipmapMode ToVkMipmapMode(Filter f) {
    return f == Filter::Nearest ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
}

VkSamplerAddressMode ToVkAddressMode(AddressMode m) {
    switch (m) {
        case AddressMode::Repeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case AddressMode::Mirror: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case AddressMode::ClampToEdge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case AddressMode::ClampToBorder: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case AddressMode::MirrorOnce: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    }
    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

VkCompareOp ToVkCompareOp(CompareOp op) { return static_cast<VkCompareOp>(static_cast<uint32_t>(op)); }

VkBorderColor ToVkBorderColor(BorderColor bc) {
    switch (bc) {
        case BorderColor::TransparentBlack: return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        case BorderColor::OpaqueBlack: return VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        case BorderColor::OpaqueWhite: return VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        case BorderColor::Custom: return VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    }
    return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
}

VkPrimitiveTopology ToVkTopology(PrimitiveTopology t) {
    return static_cast<VkPrimitiveTopology>(static_cast<uint32_t>(t));
}
VkPolygonMode ToVkPolygonMode(PolygonMode m) {
    return static_cast<VkPolygonMode>(static_cast<uint32_t>(m));
}
VkFlags ToVkCullMode(CullMode c) {
    switch (c) {
        case CullMode::None: return VK_CULL_MODE_NONE;
        case CullMode::Front: return VK_CULL_MODE_FRONT_BIT;
        case CullMode::Back: return VK_CULL_MODE_BACK_BIT;
    }
    return VK_CULL_MODE_BACK_BIT;
}
VkFrontFace ToVkFrontFace(FrontFace f) {
    return f == FrontFace::Clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
}
VkBlendFactor ToVkBlendFactor(BlendFactor b) {
    switch (b) {
        case BlendFactor::Zero: return VK_BLEND_FACTOR_ZERO;
        case BlendFactor::One: return VK_BLEND_FACTOR_ONE;
        case BlendFactor::SrcColor: return VK_BLEND_FACTOR_SRC_COLOR;
        case BlendFactor::OneMinusSrcColor: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SrcAlpha: return VK_BLEND_FACTOR_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DstColor: return VK_BLEND_FACTOR_DST_COLOR;
        case BlendFactor::OneMinusDstColor: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case BlendFactor::DstAlpha: return VK_BLEND_FACTOR_DST_ALPHA;
        case BlendFactor::OneMinusDstAlpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case BlendFactor::ConstantColor: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case BlendFactor::OneMinusConstantColor: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case BlendFactor::ConstantAlpha: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case BlendFactor::OneMinusConstantAlpha: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        case BlendFactor::SrcAlphaSaturate: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    }
    return VK_BLEND_FACTOR_ONE;
}
VkBlendOp ToVkBlendOp(BlendOp op) { return static_cast<VkBlendOp>(static_cast<uint32_t>(op)); }
VkStencilOp ToVkStencilOp(StencilOp op) {
    return static_cast<VkStencilOp>(static_cast<uint32_t>(op));
}

VkAttachmentLoadOp ToVkLoadOp(LoadOp op) {
    switch (op) {
        case LoadOp::Load: return VK_ATTACHMENT_LOAD_OP_LOAD;
        case LoadOp::Clear: return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case LoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    }
    return VK_ATTACHMENT_LOAD_OP_CLEAR;
}

VkAttachmentStoreOp ToVkStoreOp(StoreOp op, bool readOnly) {
    if (readOnly) return VK_ATTACHMENT_STORE_OP_NONE;  // Q-101
    return op == StoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
}

VkPipelineStageFlagBits ToVkTimestampStage(TimestampPoint pt) {
    switch (pt) {
        case TimestampPoint::TopOfPipe: return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        case TimestampPoint::BottomOfPipe: return VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        case TimestampPoint::VertexShader: return VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
        case TimestampPoint::FragmentShader: return VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        case TimestampPoint::ComputeShader: return VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        case TimestampPoint::Transfer: return VK_PIPELINE_STAGE_TRANSFER_BIT;
    }
    return VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
}

VkStateMapping ToVkStateMapping(ResourceState state) {
    switch (state) {
        case ResourceState::Undefined:
            return {VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_UNDEFINED};
        case ResourceState::Common:
            return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                    VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                    VK_IMAGE_LAYOUT_GENERAL};
        case ResourceState::VertexBuffer:
            return {VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED};
        case ResourceState::IndexBuffer:
            return {VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED};
        case ResourceState::ConstantBuffer:
            return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_UNIFORM_READ_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED};
        case ResourceState::ShaderRead:
            return {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                        VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                    VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        case ResourceState::StorageRead:
            return {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                        VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                    VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL};
        case ResourceState::StorageWrite:
            return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                        VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                    VK_ACCESS_2_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL};
        case ResourceState::StorageReadWrite:
            return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                        VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
                        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                    VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
                    VK_IMAGE_LAYOUT_GENERAL};
        case ResourceState::RenderTarget:
            return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        case ResourceState::DepthRead:
            return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        case ResourceState::DepthWrite:
            return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        case ResourceState::DepthReadWrite:
            return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        case ResourceState::ResolveSrc:
            return {VK_PIPELINE_STAGE_2_RESOLVE_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        case ResourceState::ResolveDst:
            return {VK_PIPELINE_STAGE_2_RESOLVE_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL};
        case ResourceState::CopySrc:
            return {VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                    VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        case ResourceState::CopyDst:
            return {VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL};
        case ResourceState::IndirectArgument:
            return {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED};
        case ResourceState::AccelerationStructureWrite:
            return {VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
                    VK_IMAGE_LAYOUT_GENERAL};
        case ResourceState::AccelerationStructureRead:
            return {VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR |
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
                    VK_IMAGE_LAYOUT_GENERAL};
        case ResourceState::Present:
            return {VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, VK_ACCESS_2_NONE,
                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    }
    return {};
}

VkPresentModeKHR ToVkPresentMode(PresentMode mode) {
    switch (mode) {
        case PresentMode::Fifo: return VK_PRESENT_MODE_FIFO_KHR;
        case PresentMode::Mailbox: return VK_PRESENT_MODE_MAILBOX_KHR;
        case PresentMode::Immediate: return VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

AdapterType ToAdapterType(VkPhysicalDeviceType t) {
    switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return AdapterType::DiscreteGpu;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return AdapterType::IntegratedGpu;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return AdapterType::VirtualGpu;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return AdapterType::Software;
        default: return AdapterType::Other;
    }
}

}  // namespace rhi::vulkan_backend
