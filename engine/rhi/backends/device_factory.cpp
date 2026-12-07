#include "engine/rhi/core/device.h"

namespace rhi {

namespace null_backend {
Result EnumerateNullAdapters(std::span<AdapterInfo> out, uint32_t* outCount);
Result CreateNullDevice(const DeviceDesc& desc, std::unique_ptr<Device>& out);
}  // namespace null_backend

namespace vulkan_backend {
Result EnumerateVulkanAdapters(std::span<AdapterInfo> out, uint32_t* outCount);
Result CreateVulkanDevice(const DeviceDesc& desc, std::unique_ptr<Device>& out);
}  // namespace vulkan_backend

Result EnumerateAdapters(BackendType backend, std::span<AdapterInfo> out, uint32_t* outCount) {
    if (backend == BackendType::Auto) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "EnumerateAdapters does not accept BackendType::Auto");
    }
    if (!outCount) {
        return Result::Failure(ErrorCode::InvalidArgument, "outCount is null");
    }
    switch (backend) {
        case BackendType::Null:
            return null_backend::EnumerateNullAdapters(out, outCount);
        case BackendType::Vulkan:
            return vulkan_backend::EnumerateVulkanAdapters(out, outCount);
        default:
            *outCount = 0;
            return Result::Failure(ErrorCode::Unsupported, "Backend not compiled in this build");
    }
}

Result CreateDevice(const DeviceDesc& desc, std::unique_ptr<Device>& out) {
    out.reset();
    if (desc.backend == BackendType::Null) {
        return null_backend::CreateNullDevice(desc, out);
    }
    if (desc.backend == BackendType::Vulkan) {
        return vulkan_backend::CreateVulkanDevice(desc, out);
    }
    if (desc.backend == BackendType::Auto) {
        // Auto 优先尝试 Vulkan，若无可用物理设备则回退 Null
        Result r = vulkan_backend::CreateVulkanDevice(desc, out);
        if (r.ok()) return r;
        return null_backend::CreateNullDevice(desc, out);
    }
    return Result::Failure(ErrorCode::Unsupported, "Requested backend not compiled");
}

}  // namespace rhi
