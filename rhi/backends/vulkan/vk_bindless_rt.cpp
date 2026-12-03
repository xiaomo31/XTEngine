#include "vk_internal.h"

#include <algorithm>
#include <cstring>

namespace rhi::vulkan_backend {

namespace {

uint64_t AlignUp64(uint64_t v, uint64_t a) {
    if (a <= 1) return v;
    return (v + a - 1) / a * a;
}

VkAccelerationStructureTypeKHR ToVkAsType(AccelerationStructureType t) {
    return (t == AccelerationStructureType::TopLevel)
               ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
               : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
}

VkFlags ToVkAsBuildFlags(bool allowUpdate, bool allowCompaction,
                         AccelerationStructureBuildFlags flags) {
    VkFlags out = 0;
    if (allowUpdate) out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    if (allowCompaction) out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    if (Has(flags, AccelerationStructureBuildFlags::PreferFastTrace)) {
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    } else if (Has(flags, AccelerationStructureBuildFlags::PreferFastBuild)) {
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    }
    if (Has(flags, AccelerationStructureBuildFlags::MinimizeMemory)) {
        out |= VK_BUILD_ACCELERATION_STRUCTURE_LOW_MEMORY_BIT_KHR;
    }
    return out;
}

}  // namespace

// ============================================================================
// 4.14 & 5.16 VulkanBindlessHeap
// ============================================================================
VulkanBindlessHeap::VulkanBindlessHeap(VulkanDevice* device, uint32_t heapId,
                                       const BindlessHeapDesc& desc, VkDescriptorPool pool)
    : device_(device), heapId_(heapId), pool_(pool) {
    uint32_t capsArr[4] = {desc.sampledTextures, desc.storageTextures, desc.samplers, desc.buffers};
    for (int t = 0; t < 4; ++t) {
        auto& p = pools_[t];
        p.slots.resize(static_cast<size_t>(capsArr[t]) + 1);
        p.freeList.reserve(capsArr[t]);
        for (uint32_t i = capsArr[t]; i >= 1; --i) {
            p.freeList.push_back(i);
        }
    }
}

VulkanBindlessHeap::~VulkanBindlessHeap() { DestroyNative(); }

void VulkanBindlessHeap::DestroyNative() {
    std::lock_guard<std::mutex> lock(mutex_);
    cachedSets_.clear();
    if (pool_ && device_ && device_->GetVkDevice()) {
        device_->Dp().vkDestroyDescriptorPool(device_->GetVkDevice(), pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
}

void VulkanBindlessHeap::RecordInFlightUse(const SubmissionToken& tok) {
    std::lock_guard<std::mutex> lock(mutex_);
    inFlightTokens_.push_back(tok);
}

void VulkanBindlessHeap::ReclaimPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    inFlightTokens_.erase(
        std::remove_if(inFlightTokens_.begin(), inFlightTokens_.end(),
                       [&](const SubmissionToken& t) { return device_->IsTokenComplete(t); }),
        inFlightTokens_.end());

    for (int t = 0; t < 4; ++t) {
        auto& pool = pools_[t];
        std::vector<uint32_t> remaining;
        for (uint32_t slotIdx : pool.pendingFree) {
            Slot& s = pool.slots[slotIdx];
            bool allDone = true;
            for (const auto& tok : s.safeTokens) {
                if (!device_->IsTokenComplete(tok)) {
                    allDone = false;
                    break;
                }
            }
            if (allDone) {
                s.state = VkBindlessSlotState::Free;
                s.written = false;
                s.viewH = {};
                s.samplerH = {};
                s.bufferH = {};
                s.vkView = VK_NULL_HANDLE;
                s.vkSampler = VK_NULL_HANDLE;
                s.vkBuffer = VK_NULL_HANDLE;
                s.safeTokens.clear();
                pool.freeList.push_back(slotIdx);
            } else {
                remaining.push_back(slotIdx);
            }
        }
        pool.pendingFree.swap(remaining);
    }
}

Result VulkanBindlessHeap::ValidateIndexLocked(BindlessIndex idx, BindlessType expectedType) {
    if (idx.type != expectedType) {
        return Result::Failure(ErrorCode::InvalidArgument, "BindlessIndex type mismatch");
    }
    if (idx.slot == 0) {
        return Result::Failure(ErrorCode::InvalidHandle, "BindlessIndex slot == 0");
    }
    if (idx.heapId != heapId_) {
        return Result::Failure(ErrorCode::ValidationFailed, "BindlessIndex belongs to another heap");
    }
    auto& pool = pools_[static_cast<uint32_t>(idx.type)];
    if (idx.slot >= pool.slots.size()) {
        return Result::Failure(ErrorCode::InvalidHandle, "BindlessIndex slot out of range");
    }
    const Slot& s = pool.slots[idx.slot];
    if (s.state != VkBindlessSlotState::Bound || s.generation != idx.generation) {
        return Result::Failure(ErrorCode::StaleHandle, "BindlessIndex stale or not bound");
    }
    return Result::Success();
}

bool VulkanBindlessHeap::CheckUpdateAllowedLocked() {
    if (device_->GetCaps().bindlessUpdateAfterBind) return true;
    for (const auto& tok : inFlightTokens_) {
        if (!device_->IsTokenComplete(tok)) return false;
    }
    return true;
}

void VulkanBindlessHeap::WriteSlotToSetLocked(VkDescriptorSet set, uint32_t bindingBase,
                                              BindlessType type, uint32_t slotIdx,
                                              const Slot& s) {
    if (!set) return;
    if (!s.written && (!device_->IsNullDescriptorEnabled() || type == BindlessType::Sampler)) {
        return;
    }
    VkDescriptorImageInfo ii{};
    VkDescriptorBufferInfo bi{};
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = bindingBase + static_cast<uint32_t>(type);
    w.dstArrayElement = slotIdx;
    w.descriptorCount = 1;

    switch (type) {
        case BindlessType::SampledTexture:
            if (s.written && !s.vkView) return;
            ii.imageView = s.written ? s.vkView : VK_NULL_HANDLE;
            ii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            w.pImageInfo = &ii;
            break;
        case BindlessType::StorageTexture:
            if (s.written && !s.vkView) return;
            ii.imageView = s.written ? s.vkView : VK_NULL_HANDLE;
            ii.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            w.pImageInfo = &ii;
            break;
        case BindlessType::Sampler:
            if (!s.vkSampler) return;
            ii.sampler = s.vkSampler;
            w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            w.pImageInfo = &ii;
            break;
        case BindlessType::Buffer:
            if (s.written && !s.vkBuffer) return;
            bi.buffer = s.written ? s.vkBuffer : VK_NULL_HANDLE;
            bi.offset = s.written ? s.bufOffset : 0;
            bi.range = s.written ? s.bufSize : VK_WHOLE_SIZE;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = &bi;
            break;
    }
    device_->Dp().vkUpdateDescriptorSets(device_->GetVkDevice(), 1, &w, 0, nullptr);
}

VkDescriptorSet VulkanBindlessHeap::GetOrCreateDescriptorSet(
    uint32_t bindingBase, VkFlags stageFlags, VkDescriptorSetLayout compatibleLayout) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pool_ || !compatibleLayout) return VK_NULL_HANDLE;

    CachedSetKey key{bindingBase, stageFlags};
    auto it = cachedSets_.find(key);
    if (it != cachedSets_.end()) return it->second;

    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &compatibleLayout;

    VkDescriptorSet dset = VK_NULL_HANDLE;
    if (device_->Dp().vkAllocateDescriptorSets(device_->GetVkDevice(), &dsai, &dset) !=
        VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }

    for (uint32_t t = 0; t < 4; ++t) {
        BindlessType btype = static_cast<BindlessType>(t);
        const auto& pool = pools_[t];
        for (uint32_t slotIdx = 1; slotIdx < static_cast<uint32_t>(pool.slots.size()); ++slotIdx) {
            const Slot& s = pool.slots[slotIdx];
            if (s.state == VkBindlessSlotState::Bound) {
                WriteSlotToSetLocked(dset, bindingBase, btype, slotIdx, s);
            }
        }
    }
    cachedSets_[key] = dset;
    return dset;
}

void VulkanBindlessHeap::CollectWrittenResources(
    std::vector<Handle<TextureView>>& outSampledViews,
    std::vector<Handle<TextureView>>& outStorageViews,
    std::vector<Handle<Buffer>>& outStorageBuffers) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& s : pools_[static_cast<uint32_t>(BindlessType::SampledTexture)].slots) {
        if (s.state == VkBindlessSlotState::Bound && s.written && s.viewH.IsValid()) {
            outSampledViews.push_back(s.viewH);
        }
    }
    for (const auto& s : pools_[static_cast<uint32_t>(BindlessType::StorageTexture)].slots) {
        if (s.state == VkBindlessSlotState::Bound && s.written && s.viewH.IsValid()) {
            outStorageViews.push_back(s.viewH);
        }
    }
    for (const auto& s : pools_[static_cast<uint32_t>(BindlessType::Buffer)].slots) {
        if (s.state == VkBindlessSlotState::Bound && s.written && s.bufferH.IsValid()) {
            outStorageBuffers.push_back(s.bufferH);
        }
    }
}

Result VulkanBindlessHeap::Allocate(BindlessType type, BindlessIndex* out) {
    if (!out) return Result::Failure(ErrorCode::InvalidArgument, "BindlessIndex out is null");
    *out = {};
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;

    ReclaimPending();
    std::lock_guard<std::mutex> lock(mutex_);
    auto& pool = pools_[static_cast<uint32_t>(type)];
    if (pool.freeList.empty()) {
        return Result::Failure(ErrorCode::OutOfMemory, "BindlessHeap type capacity exhausted");
    }
    uint32_t slot = pool.freeList.back();
    pool.freeList.pop_back();
    Slot& s = pool.slots[slot];
    s.state = VkBindlessSlotState::Bound;
    s.written = false;
    for (const auto& [key, dset] : cachedSets_) {
        WriteSlotToSetLocked(dset, key.bindingBase, type, slot, s);
    }
    out->type = type;
    out->slot = slot;
    out->generation = s.generation;
    out->heapId = heapId_;
    return Result::Success();
}

Result VulkanBindlessHeap::WriteTexture(BindlessIndex idx, Handle<TextureView> viewH) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::SampledTexture);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight");
    }
    ErrorCode ec = device_->textureViews_.Validate(viewH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* tv = device_->textureViews_.Get(viewH, device_->GetId());
    auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
    if (!tex || !Has(tex->info.usage, TextureUsage::Sampled) ||
        !Has(device_->QueryFormatSupport(tv->format), FormatSupport::Sampled)) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "WriteTexture requires Sampled texture and supported format");
    }
    FormatInfo fi = GetStaticFormatInfo(tv->format, TextureAspect::All);
    if (fi.depth && fi.stencil && tv->aspect == TextureAspect::All) {
        return Result::Failure(
            ErrorCode::InvalidArgument,
            "Combined depth/stencil Bindless sampled view forbids TextureAspect::All");
    }

    Slot& s = pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot];
    s.written = true;
    s.viewH = viewH;
    s.vkView = tv->view;
    for (const auto& [key, dset] : cachedSets_) {
        WriteSlotToSetLocked(dset, key.bindingBase, BindlessType::SampledTexture, idx.slot, s);
    }
    return Result::Success();
}

Result VulkanBindlessHeap::WriteStorageTexture(BindlessIndex idx, Handle<TextureView> viewH) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::StorageTexture);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight");
    }
    ErrorCode ec = device_->textureViews_.Validate(viewH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* tv = device_->textureViews_.Get(viewH, device_->GetId());
    auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
    if (!tex || !Has(tex->info.usage, TextureUsage::Storage) || tex->info.sampleCount != 1 ||
        tv->mipCount != 1 || tv->viewType == TextureViewType::Cube ||
        tv->viewType == TextureViewType::CubeArray ||
        !Has(device_->QueryFormatSupport(tv->format), FormatSupport::Storage)) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "Invalid StorageTexture for BindlessHeap");
    }

    Slot& s = pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot];
    s.written = true;
    s.viewH = viewH;
    s.vkView = tv->view;
    for (const auto& [key, dset] : cachedSets_) {
        WriteSlotToSetLocked(dset, key.bindingBase, BindlessType::StorageTexture, idx.slot, s);
    }
    return Result::Success();
}

Result VulkanBindlessHeap::WriteSampler(BindlessIndex idx, Handle<Sampler> sampH) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::Sampler);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight");
    }
    ErrorCode ec = device_->samplers_.Validate(sampH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* samp = device_->samplers_.Get(sampH, device_->GetId());

    Slot& s = pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot];
    s.written = true;
    s.samplerH = sampH;
    s.vkSampler = samp->sampler;
    for (const auto& [key, dset] : cachedSets_) {
        WriteSlotToSetLocked(dset, key.bindingBase, BindlessType::Sampler, idx.slot, s);
    }
    return Result::Success();
}

Result VulkanBindlessHeap::WriteBuffer(BindlessIndex idx, Handle<Buffer> bufH, uint64_t offset,
                                       uint64_t size) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::Buffer);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight");
    }
    ErrorCode ec = device_->buffers_.Validate(bufH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* buf = device_->buffers_.Get(bufH, device_->GetId());
    if (!Has(buf->info.usage, BufferUsage::Storage) || buf->info.memory == MemoryType::Upload) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "Bindless WriteBuffer requires non-Upload BufferUsage::Storage");
    }
    if (offset >= buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "WriteBuffer offset out of bounds");
    }
    uint64_t resolvedSize = (size == 0) ? (buf->info.size - offset) : size;
    const auto& caps = device_->GetCaps();
    if (resolvedSize == 0 || (resolvedSize % 4) != 0 || offset + resolvedSize > buf->info.size ||
        (offset % caps.minStorageBufferOffsetAlignment) != 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "WriteBuffer range/alignment invalid");
    }
    if (caps.maxStorageBufferRange != kUnlimited && resolvedSize > caps.maxStorageBufferRange) {
        return Result::Failure(ErrorCode::Unsupported,
                               "WriteBuffer size exceeds maxStorageBufferRange");
    }

    Slot& s = pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot];
    s.written = true;
    s.bufferH = bufH;
    s.vkBuffer = buf->buffer;
    s.bufOffset = offset;
    s.bufSize = resolvedSize;
    for (const auto& [key, dset] : cachedSets_) {
        WriteSlotToSetLocked(dset, key.bindingBase, BindlessType::Buffer, idx.slot, s);
    }
    return Result::Success();
}

Result VulkanBindlessHeap::Free(BindlessIndex idx, std::span<const SubmissionToken> lastUses) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);

    if (idx.slot == 0) return Result::Failure(ErrorCode::InvalidHandle);
    if (idx.heapId != heapId_) return Result::Failure(ErrorCode::ValidationFailed);
    auto& pool = pools_[static_cast<uint32_t>(idx.type)];
    if (idx.slot >= pool.slots.size()) return Result::Failure(ErrorCode::InvalidHandle);
    Slot& s = pool.slots[idx.slot];
    if (s.state != VkBindlessSlotState::Bound || s.generation != idx.generation) {
        return Result::Failure(ErrorCode::StaleHandle);
    }
    for (const auto& t : lastUses) {
        if (!device_->IsIssuedQueueSubmitToken(t)) {
            return Result::Failure(
                ErrorCode::InvalidArgument,
                "BindlessHeap::Free requires valid issued queue SubmissionTokens (Q-98)");
        }
    }
    s.state = VkBindlessSlotState::PendingFree;
    s.safeTokens.assign(lastUses.begin(), lastUses.end());
    s.generation++;
    pool.pendingFree.push_back(idx.slot);
    return Result::Success();
}

Result VulkanDevice::CreateBindlessHeap(const BindlessHeapDesc& desc, Handle<BindlessHeap>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.bindless) {
        return Result::Failure(ErrorCode::Unsupported, "Bindless unsupported by Caps");
    }
    uint64_t total = static_cast<uint64_t>(desc.sampledTextures) + desc.storageTextures +
                     desc.samplers + desc.buffers;
    if (total == 0) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "BindlessHeap capacities cannot all be 0");
    }
    if (desc.sampledTextures > caps_.maxBindlessSampledTextures ||
        desc.storageTextures > caps_.maxBindlessStorageTextures ||
        desc.samplers > caps_.maxBindlessSamplers ||
        desc.buffers > caps_.maxBindlessBuffers ||
        total > caps_.maxBindlessDescriptors) {
        return Result::Failure(ErrorCode::Unsupported, "BindlessHeap capacity exceeds Caps");
    }

    constexpr uint32_t kMaxCachedSets = 8u;
    VkDescriptorPoolSize poolSizes[4] = {
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
         kMaxCachedSets * (caps_.maxBindlessSampledTextures + 1u)},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
         kMaxCachedSets * (caps_.maxBindlessStorageTextures + 1u)},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxCachedSets * (caps_.maxBindlessSamplers + 1u)},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxCachedSets * (caps_.maxBindlessBuffers + 1u)},
    };
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    if (caps_.bindlessUpdateAfterBind) {
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    }
    dpci.maxSets = kMaxCachedSets;
    dpci.poolSizeCount = 4;
    dpci.pPoolSizes = poolSizes;

    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateDescriptorPool(vkDev_, &dpci, nullptr, &pool);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateDescriptorPool(BindlessHeap)");

    uint32_t hid = nextBindlessHeapId_.fetch_add(1, std::memory_order_acq_rel);
    auto obj = std::make_unique<VulkanBindlessHeap>(this, hid, desc, pool);
    out = bindlessHeaps_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 4.16 & 5.18 AccelerationStructure
// ============================================================================
void VulkanDevice::DestroyAccelerationStructureNative(VkAccelerationStructureObj& as) {
    if (as.compactQueryPool && vkDev_) {
        dp_.vkDestroyQueryPool(vkDev_, as.compactQueryPool, nullptr);
        as.compactQueryPool = VK_NULL_HANDLE;
    }
    if (as.accel && vkDev_ && dp_.vkDestroyAccelerationStructureKHR) {
        dp_.vkDestroyAccelerationStructureKHR(vkDev_, as.accel, nullptr);
        as.accel = VK_NULL_HANDLE;
    }
    if (as.backingBuffer.IsValid()) {
        buffers_.ForceReleaseHandle(as.backingBuffer, id_,
                                    [&](VkBufferObj& b) { DestroyBufferNative(b); });
        as.backingBuffer = {};
    }
}

Result VulkanDevice::GetAccelerationStructureBuildSizes(
    const AccelerationStructureDesc& desc, AccelerationStructureBuildFlags flags,
    AccelerationStructureBuildSizes* out) const {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!out) return Result::Failure(ErrorCode::InvalidArgument, "out is null");
    *out = {};
    if ((!caps_.rayTracing && !caps_.rayQuery) || !dp_.vkGetAccelerationStructureBuildSizesKHR) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing/RayQuery unsupported by Caps");
    }
    if (desc.allowUpdate && !caps_.rayTracingUpdate) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Update unsupported");
    }
    if (desc.allowCompaction && !caps_.rayTracingCompaction) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Compaction unsupported");
    }

    std::vector<VkAccelerationStructureGeometryKHR> vkGeoms;
    std::vector<uint32_t> maxPrimCounts;

    if (desc.type == AccelerationStructureType::TopLevel) {
        if (desc.maxInstanceCount == 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "TopLevel AS requires maxInstanceCount > 0");
        }
        VkAccelerationStructureGeometryKHR g{};
        g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        g.geometry.instances.sType =
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        g.geometry.instances.arrayOfPointers = VK_FALSE;
        vkGeoms.push_back(g);
        maxPrimCounts.push_back(desc.maxInstanceCount);
    } else {
        if (desc.geometries.empty()) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "BottomLevel AS requires non-empty geometries");
        }
        vkGeoms.reserve(desc.geometries.size());
        maxPrimCounts.reserve(desc.geometries.size());
        for (const auto& gd : desc.geometries) {
            VkAccelerationStructureGeometryKHR g{};
            g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            if (gd.kind == GeometryDesc::Kind::Triangles) {
                const auto& t = gd.triangles;
                if (t.vertexCount == 0 || (t.vertexStride != 12 && t.vertexStride != 16)) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Invalid triangle vertexCount/vertexStride");
                }
                uint32_t prims = 0;
                if (t.indexCount > 0) {
                    if ((t.indexCount % 3) != 0) {
                        return Result::Failure(
                            ErrorCode::InvalidArgument,
                            "Indexed triangle indexCount must be multiple of 3");
                    }
                    prims = t.indexCount / 3;
                } else {
                    if ((t.vertexCount % 3) != 0) {
                        return Result::Failure(
                            ErrorCode::InvalidArgument,
                            "Non-indexed triangle vertexCount must be multiple of 3");
                    }
                    prims = t.vertexCount / 3;
                }
                g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                g.flags = t.opaque ? static_cast<VkFlags>(VK_GEOMETRY_OPAQUE_BIT_KHR) : 0u;
                g.geometry.triangles.sType =
                    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
                g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
                g.geometry.triangles.vertexStride = t.vertexStride;
                g.geometry.triangles.maxVertex = t.vertexCount - 1;
                g.geometry.triangles.indexType =
                    (t.indexCount == 0)
                        ? VK_INDEX_TYPE_NONE_KHR
                        : (t.indexFormat == IndexFormat::UInt16 ? VK_INDEX_TYPE_UINT16
                                                                : VK_INDEX_TYPE_UINT32);
                vkGeoms.push_back(g);
                maxPrimCounts.push_back(prims);
            } else {
                const auto& a = gd.aabbs;
                if (a.count == 0 || a.stride < 24 || (a.stride % 8) != 0) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Invalid AABB geometry desc");
                }
                g.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
                g.geometry.aabbs.sType =
                    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
                g.geometry.aabbs.stride = a.stride;
                vkGeoms.push_back(g);
                maxPrimCounts.push_back(a.count);
            }
        }
    }

    VkAccelerationStructureBuildGeometryInfoKHR bgi{};
    bgi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bgi.type = ToVkAsType(desc.type);
    bgi.flags = ToVkAsBuildFlags(desc.allowUpdate, desc.allowCompaction, flags);
    bgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bgi.geometryCount = static_cast<uint32_t>(vkGeoms.size());
    bgi.pGeometries = vkGeoms.data();

    VkAccelerationStructureBuildSizesInfoKHR sizesInfo{};
    sizesInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    dp_.vkGetAccelerationStructureBuildSizesKHR(
        vkDev_, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bgi, maxPrimCounts.data(),
        &sizesInfo);

    out->resultBytes = std::max<uint64_t>(256ull, sizesInfo.accelerationStructureSize);
    out->buildScratchBytes =
        AlignUp64(std::max<uint64_t>(256ull, sizesInfo.buildScratchSize), asScratchAlign_);
    out->updateScratchBytes =
        desc.allowUpdate
            ? AlignUp64(std::max<uint64_t>(256ull, sizesInfo.updateScratchSize), asScratchAlign_)
            : 0;
    return Result::Success();
}

Result VulkanDevice::GetAccelerationStructureCompactedSize(Handle<AccelerationStructure> srcH,
                                                           uint64_t* out) const {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!out) return Result::Failure(ErrorCode::InvalidArgument, "out is null");
    *out = 0;
    if ((!caps_.rayTracing && !caps_.rayQuery) || !caps_.rayTracingCompaction) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing compaction unsupported");
    }
    ErrorCode ec = accelStructs_.Validate(srcH, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* src = accelStructs_.Get(srcH, id_);
    if (!src->allowCompaction || !src->compactQueryPool) {
        return Result::Failure(ErrorCode::Unsupported,
                               "Source AS created with allowCompaction=false");
    }
    if (!src->IsBuildCompleteOnCpu()) {
        return Result::Failure(ErrorCode::NotReady, "Source AS build not yet complete on CPU");
    }

    uint64_t cached = src->cachedCompactedSize.load(std::memory_order_acquire);
    if (cached == 0) {
        uint64_t queried = 0;
        VkResult vr = dp_.vkGetQueryPoolResults(
            vkDev_, src->compactQueryPool, 0, 1, sizeof(uint64_t), &queried, sizeof(uint64_t),
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkGetQueryPoolResults(CompactedSize)");
        cached = std::max<uint64_t>(16ull, queried);
        src->cachedCompactedSize.store(cached, std::memory_order_release);
    }
    *out = cached;
    return Result::Success();
}

Result VulkanDevice::CreateAccelerationStructure(const AccelerationStructureDesc& desc,
                                                 Handle<AccelerationStructure>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if ((!caps_.rayTracing && !caps_.rayQuery) || !dp_.vkCreateAccelerationStructureKHR) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing/RayQuery unsupported by Caps");
    }
    if (desc.allowUpdate && !caps_.rayTracingUpdate) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Update unsupported");
    }
    if (desc.allowCompaction && !caps_.rayTracingCompaction) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Compaction unsupported");
    }

    auto obj = std::make_unique<VkAccelerationStructureObj>();
    obj->type = desc.type;
    obj->allowUpdate = desc.allowUpdate;
    obj->allowCompaction = desc.allowCompaction;

    if (desc.explicitSize > 0) {
        if (desc.allowUpdate || desc.allowCompaction) {
            return Result::Failure(
                ErrorCode::InvalidArgument,
                "Compact target AS must have allowUpdate=false and allowCompaction=false");
        }
        ErrorCode ec = accelStructs_.Validate(desc.compactSource, id_);
        if (ec != ErrorCode::Ok) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Compact target AS requires valid compactSource");
        }
        auto* src = accelStructs_.Get(desc.compactSource, id_);
        if (!src->allowCompaction) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "compactSource was not created with allowCompaction=true");
        }
        if (!src->IsBuildCompleteOnCpu()) {
            return Result::Failure(ErrorCode::NotReady,
                                   "compactSource build not yet complete on CPU");
        }
        uint64_t minCompSize = 0;
        r = GetAccelerationStructureCompactedSize(desc.compactSource, &minCompSize);
        if (!r.ok()) return r;
        if (src->type != desc.type || desc.explicitSize < minCompSize) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Compact target type mismatch or explicitSize < compactedSize");
        }
        obj->isCompactTarget = true;
        obj->compactSource = desc.compactSource;
        obj->sizeBytes = desc.explicitSize;
        obj->maxInstanceCount = src->maxInstanceCount;
        obj->geomSigs = src->geomSigs;
    } else {
        AccelerationStructureBuildSizes sz{};
        r = GetAccelerationStructureBuildSizes(desc, AccelerationStructureBuildFlags::None, &sz);
        if (!r.ok()) return r;
        // 兼容运行期动态传入 PreferFastTrace / PreferFastBuild 标志，取三种构建模式的包络上限防止越界
        for (AccelerationStructureBuildFlags f :
             {AccelerationStructureBuildFlags::PreferFastTrace,
              AccelerationStructureBuildFlags::PreferFastBuild}) {
            AccelerationStructureBuildSizes fsz{};
            if (GetAccelerationStructureBuildSizes(desc, f, &fsz).ok()) {
                sz.resultBytes = std::max(sz.resultBytes, fsz.resultBytes);
                sz.buildScratchBytes = std::max(sz.buildScratchBytes, fsz.buildScratchBytes);
                sz.updateScratchBytes = std::max(sz.updateScratchBytes, fsz.updateScratchBytes);
            }
        }
        obj->sizeBytes = sz.resultBytes;
        obj->buildScratchBytes = sz.buildScratchBytes;
        obj->updateScratchBytes = sz.updateScratchBytes;
        obj->maxInstanceCount = desc.maxInstanceCount;
        if (desc.type == AccelerationStructureType::BottomLevel) {
            for (const auto& g : desc.geometries) {
                VkAccelerationStructureObj::GeomSignature sig{};
                sig.kind = g.kind;
                if (g.kind == GeometryDesc::Kind::Triangles) {
                    sig.indexed = (g.triangles.indexCount > 0);
                    sig.indexFormat = g.triangles.indexFormat;
                    sig.maxVertexCount = g.triangles.vertexCount;
                    sig.maxIndexCount = g.triangles.indexCount;
                } else {
                    sig.maxAabbCount = g.aabbs.count;
                }
                obj->geomSigs.push_back(sig);
            }
        }
    }

    Handle<Buffer> backingBuf{};
    r = AllocateInternalDeviceBuffer(obj->sizeBytes,
                                     VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true, false, backingBuf);
    if (!r.ok()) return r;
    auto* bObj = buffers_.Get(backingBuf, id_);

    VkAccelerationStructureCreateInfoKHR asci{};
    asci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    asci.buffer = bObj->buffer;
    asci.offset = 0;
    asci.size = obj->sizeBytes;
    asci.type = ToVkAsType(desc.type);

    VkAccelerationStructureKHR vkAs = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateAccelerationStructureKHR(vkDev_, &asci, nullptr, &vkAs);
    if (vr != VK_SUCCESS) {
        buffers_.ForceReleaseHandle(backingBuf, id_,
                                    [&](VkBufferObj& b) { DestroyBufferNative(b); });
        return VkResultToRhi(vr, "vkCreateAccelerationStructureKHR");
    }

    if (desc.allowCompaction) {
        VkQueryPoolCreateInfo qpci{};
        qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qpci.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        qpci.queryCount = 1;
        vr = dp_.vkCreateQueryPool(vkDev_, &qpci, nullptr, &obj->compactQueryPool);
        if (vr != VK_SUCCESS) {
            dp_.vkDestroyAccelerationStructureKHR(vkDev_, vkAs, nullptr);
            buffers_.ForceReleaseHandle(backingBuf, id_,
                                        [&](VkBufferObj& b) { DestroyBufferNative(b); });
            return VkResultToRhi(vr, "vkCreateQueryPool(ASCompactedSize)");
        }
    }

    VkAccelerationStructureDeviceAddressInfoKHR adai{};
    adai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    adai.accelerationStructure = vkAs;
    obj->accel = vkAs;
    obj->backingBuffer = backingBuf;
    obj->deviceAddress = dp_.vkGetAccelerationStructureDeviceAddressKHR
                             ? dp_.vkGetAccelerationStructureDeviceAddressKHR(vkDev_, &adai)
                             : bObj->internalDeviceAddress;

    out = accelStructs_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 4.18 RayTracingPipeline
// ============================================================================
void VulkanDevice::DestroyRayTracingPipelineNative(VkRayTracingPipelineObj& rt) {
    if (rt.pipeline && vkDev_) {
        dp_.vkDestroyPipeline(vkDev_, rt.pipeline, nullptr);
        rt.pipeline = VK_NULL_HANDLE;
    }
}

Result VulkanDevice::CreateRayTracingPipeline(const RayTracingPipelineDesc& desc,
                                              Handle<RayTracingPipeline>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.rayTracing || !dp_.vkCreateRayTracingPipelinesKHR ||
        !dp_.vkGetRayTracingShaderGroupHandlesKHR) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing unsupported by Caps");
    }
    auto* pl = pipelineLayouts_.Get(desc.layout, id_);
    if (!pl) return Result::Failure(pipelineLayouts_.Validate(desc.layout, id_));

    if (desc.maxRecursionDepth == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "maxRecursionDepth must be >= 1");
    }
    if (desc.maxRecursionDepth > caps_.maxRayRecursionDepth) {
        return Result::Failure(ErrorCode::Unsupported,
                               "maxRecursionDepth exceeds Caps.maxRayRecursionDepth");
    }
    if (caps_.maxRayPayloadSize != kUnlimited && desc.maxPayloadSize > caps_.maxRayPayloadSize) {
        return Result::Failure(ErrorCode::Unsupported, "maxPayloadSize exceeds Caps");
    }
    if (caps_.maxRayAttributeSize != kUnlimited &&
        desc.maxAttributeSize > caps_.maxRayAttributeSize) {
        return Result::Failure(ErrorCode::Unsupported, "maxAttributeSize exceeds Caps");
    }

    bool hasRayGen = false;
    std::vector<Handle<Shader>> usedShaders;
    std::vector<VkPipelineShaderStageCreateInfo> vkStages;
    std::vector<VkRayTracingShaderGroupCreateInfoKHR> vkGroups;
    vkGroups.reserve(desc.groups.size());

    auto addStage = [&](Handle<Shader> sh, ShaderStage expectedStage,
                        uint32_t& outStageIdx) -> Result {
        ErrorCode ec = shaders_.Validate(sh, id_);
        if (ec != ErrorCode::Ok) return Result::Failure(ec);
        auto* s = shaders_.Get(sh, id_);
        if (s->stage != expectedStage) {
            return Result::Failure(ErrorCode::InvalidArgument, "ShaderGroup stage mismatch");
        }
        outStageIdx = static_cast<uint32_t>(vkStages.size());
        VkPipelineShaderStageCreateInfo ssci{};
        ssci.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ssci.stage = ToVkShaderStage(expectedStage);
        ssci.module = s->module;
        ssci.pName = s->entryPoint.c_str();
        vkStages.push_back(ssci);
        usedShaders.push_back(sh);
        return Result::Success();
    };

    for (const auto& g : desc.groups) {
        VkRayTracingShaderGroupCreateInfoKHR sg{};
        sg.sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        sg.generalShader = VK_SHADER_UNUSED_KHR;
        sg.closestHitShader = VK_SHADER_UNUSED_KHR;
        sg.anyHitShader = VK_SHADER_UNUSED_KHR;
        sg.intersectionShader = VK_SHADER_UNUSED_KHR;

        if (g.type == ShaderStage::RayGen || g.type == ShaderStage::Miss ||
            g.type == ShaderStage::Callable) {
            if (!g.shader.IsValid() || g.closestHit.IsValid() || g.anyHit.IsValid() ||
                g.intersection.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "RayGen/Miss/Callable group requires shader only (C-49)");
            }
            sg.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
            r = addStage(g.shader, g.type, sg.generalShader);
            if (!r.ok()) return r;
            if (g.type == ShaderStage::RayGen) hasRayGen = true;
        } else if (g.type == ShaderStage::ClosestHit || g.type == ShaderStage::Intersection) {
            if (g.shader.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Hit group must not set shader field (C-49)");
            }
            if (!g.closestHit.IsValid() && !g.intersection.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Hit group requires closestHit or intersection");
            }
            if (g.type == ShaderStage::ClosestHit && g.intersection.IsValid()) {
                return Result::Failure(
                    ErrorCode::InvalidArgument,
                    "Procedural hit group with intersection must use type=Intersection");
            }
            if (g.type == ShaderStage::Intersection && !g.intersection.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Intersection hit group requires intersection shader");
            }
            sg.type = (g.type == ShaderStage::Intersection)
                          ? VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR
                          : VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
            if (g.closestHit.IsValid()) {
                r = addStage(g.closestHit, ShaderStage::ClosestHit, sg.closestHitShader);
                if (!r.ok()) return r;
            }
            if (g.anyHit.IsValid()) {
                r = addStage(g.anyHit, ShaderStage::AnyHit, sg.anyHitShader);
                if (!r.ok()) return r;
            }
            if (g.intersection.IsValid()) {
                r = addStage(g.intersection, ShaderStage::Intersection, sg.intersectionShader);
                if (!r.ok()) return r;
            }
        } else {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Invalid ShaderGroupDesc.type (AnyHit cannot be standalone)");
        }
        vkGroups.push_back(sg);
    }

    if (!hasRayGen) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "RayTracingPipeline requires at least one RayGen group");
    }

    VkRayTracingPipelineCreateInfoKHR rtpci{};
    rtpci.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
    rtpci.stageCount = static_cast<uint32_t>(vkStages.size());
    rtpci.pStages = vkStages.data();
    rtpci.groupCount = static_cast<uint32_t>(vkGroups.size());
    rtpci.pGroups = vkGroups.data();
    rtpci.maxPipelineRayRecursionDepth = desc.maxRecursionDepth;
    rtpci.layout = pl->layout;

    VkPipeline vkPipe = VK_NULL_HANDLE;
    VkResult vr = VK_ERROR_INITIALIZATION_FAILED;
    {
        std::lock_guard<std::mutex> blk(vkPipelineBuildMutex_);
        vr = dp_.vkCreateRayTracingPipelinesKHR(vkDev_, VK_NULL_HANDLE, vkPipelineCache_, 1,
                                                &rtpci, nullptr, &vkPipe);
    }
    if (vr != VK_SUCCESS) {
        return Result::Failure(ErrorCode::ShaderCompileFailed,
                               "vkCreateRayTracingPipelinesKHR failed");
    }

    const uint32_t groupCount = static_cast<uint32_t>(vkGroups.size());
    std::vector<std::byte> handleBlob(static_cast<size_t>(groupCount) * rtHandleSize_);
    vr = dp_.vkGetRayTracingShaderGroupHandlesKHR(vkDev_, vkPipe, 0, groupCount, handleBlob.size(),
                                                  handleBlob.data());
    if (vr != VK_SUCCESS) {
        dp_.vkDestroyPipeline(vkDev_, vkPipe, nullptr);
        return VkResultToRhi(vr, "vkGetRayTracingShaderGroupHandlesKHR");
    }

    pl->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
    for (auto sh : usedShaders) {
        if (auto* s = shaders_.Get(sh, id_)) {
            s->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    auto obj = std::make_unique<VkRayTracingPipelineObj>();
    obj->pipeline = vkPipe;
    obj->layout = desc.layout;
    obj->groups.assign(desc.groups.begin(), desc.groups.end());
    obj->shaders = std::move(usedShaders);
    obj->groupHandlesBlob = std::move(handleBlob);
    obj->handleSize = rtHandleSize_;
    obj->maxRecursionDepth = desc.maxRecursionDepth;
    obj->maxPayloadSize = desc.maxPayloadSize;
    obj->maxAttributeSize = desc.maxAttributeSize;
    obj->status = PipelineStatus::Ready;
    out = rtPipelines_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 4.17 & 5.19 ShaderBindingTable
// ============================================================================
void VulkanDevice::DestroyShaderBindingTableNative(VkShaderBindingTableObj& sbt) {
    if (sbt.internalBuffer.IsValid()) {
        buffers_.ForceReleaseHandle(sbt.internalBuffer, id_,
                                    [&](VkBufferObj& b) { DestroyBufferNative(b); });
        sbt.internalBuffer = {};
        sbt.mappedBase = nullptr;
    }
}

Result VulkanDevice::CreateShaderBindingTable(const ShaderBindingTableDesc& desc,
                                              Handle<ShaderBindingTable>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.rayTracing) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing unsupported by Caps");
    }
    ErrorCode ec = rtPipelines_.Validate(desc.pipeline, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* rt = rtPipelines_.Get(desc.pipeline, id_);
    if (rt->GetStatus() != PipelineStatus::Ready) {
        return Result::Failure(ErrorCode::InvalidState, "RayTracingPipeline not Ready");
    }
    if (desc.rayGenRecords < 1) {
        return Result::Failure(ErrorCode::InvalidArgument, "SBT requires rayGenRecords >= 1");
    }

    uint64_t totalRecords = static_cast<uint64_t>(desc.rayGenRecords) + desc.missRecords +
                            desc.hitRecords + desc.callableRecords;
    if (caps_.maxSbtRecords != kUnlimited && totalRecords > caps_.maxSbtRecords) {
        return Result::Failure(ErrorCode::Unsupported, "SBT total records exceed Caps");
    }

    const uint64_t baseAlign = std::max<uint64_t>(64ull, rtBaseAlign_);
    constexpr uint64_t kMaxStride = 4096ull;
    uint64_t stride64 = AlignUp64(static_cast<uint64_t>(rtHandleSize_) + desc.maxLocalDataSize,
                                  baseAlign);
    if (stride64 > kMaxStride) {
        return Result::Failure(ErrorCode::Unsupported,
                               "SBT record stride exceeds backend limit (4096B)");
    }

    auto obj = std::make_unique<VkShaderBindingTableObj>();
    obj->device = this;
    obj->pipeline = desc.pipeline;
    obj->handleSize = rtHandleSize_;
    obj->counts[0] = desc.rayGenRecords;
    obj->counts[1] = desc.missRecords;
    obj->counts[2] = desc.hitRecords;
    obj->counts[3] = desc.callableRecords;
    obj->maxLocalDataSize = desc.maxLocalDataSize;
    obj->allowLocalDataUpdate = desc.allowLocalDataUpdate;

    uint64_t offset = 0;
    for (int i = 0; i < 4; ++i) {
        offset = AlignUp64(offset, baseAlign);
        obj->regionOffsets[i] = offset;
        obj->strides[i] = static_cast<uint32_t>(stride64);
        offset += stride64 * obj->counts[i];
        obj->written[i].assign(obj->counts[i], false);
        obj->groupIndices[i].assign(obj->counts[i], 0);
        obj->localData[i].resize(obj->counts[i]);
    }

    Handle<Buffer> sbtBuf{};
    r = AllocateInternalDeviceBuffer(std::max<uint64_t>(offset, baseAlign),
                                     VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR |
                                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                     false, true, sbtBuf);
    if (!r.ok()) return r;
    auto* bObj = buffers_.Get(sbtBuf, id_);
    obj->internalBuffer = sbtBuf;
    obj->mappedBase = bObj->mappedPtr;
    obj->baseDeviceAddress = bObj->internalDeviceAddress;

    rt->sbtRefs.fetch_add(1, std::memory_order_acq_rel);
    out = sbts_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VkShaderBindingTableObj::WriteRecord(const SbtRecord& rec) {
    if (built) {
        return Result::Failure(ErrorCode::InvalidState, "Cannot WriteRecord after SBT Build (C-41)");
    }
    uint32_t reg = static_cast<uint32_t>(rec.region);
    if (reg >= 4 || rec.index >= counts[reg]) {
        return Result::Failure(ErrorCode::InvalidArgument, "SBT record index out of bounds");
    }
    if (rec.localData.size() > maxLocalDataSize) {
        return Result::Failure(ErrorCode::InvalidArgument, "SBT localData exceeds maxLocalDataSize");
    }
    auto* rt = device->rtPipelines_.Get(pipeline, device->GetId());
    if (!rt) return Result::Failure(ErrorCode::StaleHandle, "Parent RayTracingPipeline destroyed");

    ShaderStage gtype{};
    Result r = rt->GetGroupType(rec.groupIndex, &gtype);
    if (!r.ok()) return r;

    bool match = false;
    switch (rec.region) {
        case SbtRegion::RayGen: match = (gtype == ShaderStage::RayGen); break;
        case SbtRegion::Miss: match = (gtype == ShaderStage::Miss); break;
        case SbtRegion::Hit:
            match = (gtype == ShaderStage::ClosestHit || gtype == ShaderStage::Intersection);
            break;
        case SbtRegion::Callable: match = (gtype == ShaderStage::Callable); break;
    }
    if (!match) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "SBT record groupIndex type mismatch (C-41)");
    }

    written[reg][rec.index] = true;
    groupIndices[reg][rec.index] = rec.groupIndex;
    localData[reg][rec.index].assign(rec.localData.begin(), rec.localData.end());
    return Result::Success();
}

Result VkShaderBindingTableObj::Build() {
    if (built) {
        return Result::Failure(ErrorCode::InvalidState, "SBT already built (C-41)");
    }
    for (uint32_t i = 0; i < counts[0]; ++i) {
        if (!written[0][i]) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "All RayGen records must be written before SBT Build");
        }
    }
    auto* rt = device->rtPipelines_.Get(pipeline, device->GetId());
    if (!rt) return Result::Failure(ErrorCode::StaleHandle, "Parent RayTracingPipeline destroyed");

    if (mappedBase) {
        auto* dstBytes = static_cast<std::byte*>(mappedBase);
        for (int reg = 0; reg < 4; ++reg) {
            for (uint32_t i = 0; i < counts[reg]; ++i) {
                if (!written[reg][i]) continue;
                uint64_t off = regionOffsets[reg] + static_cast<uint64_t>(i) * strides[reg];
                uint32_t gid = groupIndices[reg][i];
                const size_t hOff = static_cast<size_t>(gid) * handleSize;
                if (hOff + handleSize <= rt->groupHandlesBlob.size()) {
                    std::memcpy(dstBytes + off, rt->groupHandlesBlob.data() + hOff, handleSize);
                }
                if (!localData[reg][i].empty()) {
                    std::memcpy(dstBytes + off + handleSize, localData[reg][i].data(),
                                localData[reg][i].size());
                }
            }
        }
    }
    built = true;
    return Result::Success();
}

Result VkShaderBindingTableObj::UpdateLocalData(SbtRegion region, uint32_t index,
                                                std::span<const std::byte> data,
                                                const SubmissionToken& readyAfter) {
    if (!allowLocalDataUpdate || !built) {
        return Result::Failure(
            ErrorCode::InvalidState,
            "UpdateLocalData requires allowLocalDataUpdate=true and Build() (C-41)");
    }
    uint32_t reg = static_cast<uint32_t>(region);
    if (reg >= 4 || index >= counts[reg] || !written[reg][index] ||
        data.size() > maxLocalDataSize) {
        return Result::Failure(ErrorCode::InvalidArgument, "UpdateLocalData invalid record/size");
    }
    if (readyAfter.IsValid()) {
        if (!device->IsIssuedQueueSubmitToken(readyAfter)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "UpdateLocalData readyAfter must be issued queue token (Q-98)");
        }
        if (!device->IsTokenComplete(readyAfter)) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "UpdateLocalData cannot run before readyAfter completes");
        }
    } else if (everSubmitted) {
        return Result::Failure(
            ErrorCode::InvalidState,
            "SBT already submitted; UpdateLocalData requires completed readyAfter token");
    }

    localData[reg][index].assign(data.begin(), data.end());
    if (mappedBase && !data.empty()) {
        auto* dstBytes = static_cast<std::byte*>(mappedBase);
        uint64_t off = regionOffsets[reg] + static_cast<uint64_t>(index) * strides[reg] + handleSize;
        std::memcpy(dstBytes + off, data.data(), data.size());
    }
    return Result::Success();
}

VkStridedDeviceAddressRegionKHR VkShaderBindingTableObj::GetVkRegion(SbtRegion r,
                                                                     uint32_t startIndex,
                                                                     bool singleRecord) const {
    uint32_t reg = static_cast<uint32_t>(r);
    if (reg >= 4 || counts[reg] == 0 || startIndex >= counts[reg]) {
        return VkStridedDeviceAddressRegionKHR{0, 0, 0};
    }
    VkStridedDeviceAddressRegionKHR out{};
    out.deviceAddress =
        baseDeviceAddress + regionOffsets[reg] + static_cast<uint64_t>(startIndex) * strides[reg];
    out.stride = strides[reg];
    out.size = singleRecord
                   ? strides[reg]
                   : static_cast<uint64_t>(counts[reg] - startIndex) * strides[reg];
    return out;
}

}  // namespace rhi::vulkan_backend
