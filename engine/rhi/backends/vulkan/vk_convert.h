#pragma once

#include "engine/rhi/core/rhi.h"
#include "vk_loader.h"

namespace rhi::vulkan_backend {

struct VkStateMapping {
    VkFlags64 stageMask = VK_PIPELINE_STAGE_2_NONE;
    VkFlags64 accessMask = VK_ACCESS_2_NONE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

Result VkResultToRhi(VkResult vr, const char* context = "");
VkFormat ToVkFormat(Format fmt);
VkImageType ToVkImageType(TextureType type);
VkImageViewType ToVkImageViewType(TextureViewType type);
VkFlags ToVkImageAspect(Format fmt, TextureAspect aspect);
VkFlags ToVkBufferUsage(BufferUsage usage);
VkFlags ToVkImageUsage(TextureUsage usage);
VkShaderStageFlagBits ToVkShaderStage(ShaderStage stage);
VkFlags ToVkShaderStageFlags(ShaderStageFlags flags, const Caps& caps);
VkDescriptorType ToVkDescriptorType(BindingType type);
VkFilter ToVkFilter(Filter f);
VkSamplerMipmapMode ToVkMipmapMode(Filter f);
VkSamplerAddressMode ToVkAddressMode(AddressMode m);
VkCompareOp ToVkCompareOp(CompareOp op);
VkBorderColor ToVkBorderColor(BorderColor bc);
VkPrimitiveTopology ToVkTopology(PrimitiveTopology t);
VkPolygonMode ToVkPolygonMode(PolygonMode m);
VkFlags ToVkCullMode(CullMode c);
VkFrontFace ToVkFrontFace(FrontFace f);
VkBlendFactor ToVkBlendFactor(BlendFactor b);
VkBlendOp ToVkBlendOp(BlendOp op);
VkStencilOp ToVkStencilOp(StencilOp op);
VkAttachmentLoadOp ToVkLoadOp(LoadOp op);
VkAttachmentStoreOp ToVkStoreOp(StoreOp op, bool readOnly);
VkPipelineStageFlagBits ToVkTimestampStage(TimestampPoint pt);
VkStateMapping ToVkStateMapping(ResourceState state);
VkPresentModeKHR ToVkPresentMode(PresentMode mode);
AdapterType ToAdapterType(VkPhysicalDeviceType t);

}  // namespace rhi::vulkan_backend
