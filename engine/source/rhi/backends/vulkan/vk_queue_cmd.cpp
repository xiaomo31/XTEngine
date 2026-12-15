#include "vk_internal.h"

#include <algorithm>
#include <cstring>

namespace rhi::vulkan_backend {

// ============================================================================
// VulkanFence（Vulkan 1.2 Timeline Semaphore）
// ============================================================================
VulkanFence::VulkanFence(VulkanDevice* device, VkSemaphore timelineSem)
    : device_(device), semaphore_(timelineSem) {}

VulkanFence::~VulkanFence() {
    if (semaphore_ && device_ && device_->GetVkDevice()) {
        device_->Dp().vkDestroySemaphore(device_->GetVkDevice(), semaphore_, nullptr);
        semaphore_ = VK_NULL_HANDLE;
    }
}

FenceValue VulkanFence::GetCompletedValue() const {
    if (!semaphore_ || !device_ || device_->IsShutdown()) return 0;
    uint64_t val = 0;
    if (device_->Dp().vkGetSemaphoreCounterValue(device_->GetVkDevice(), semaphore_, &val) !=
        VK_SUCCESS) {
        return 0;
    }
    return val;
}

Result VulkanFence::Wait(FenceValue value, uint64_t timeoutNs) {
    if (!semaphore_ || !device_) return Result::Failure(ErrorCode::InvalidState);
    if (GetCompletedValue() >= value) return Result::Success();

    VkSemaphoreWaitInfo wi{};
    wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wi.semaphoreCount = 1;
    wi.pSemaphores = &semaphore_;
    wi.pValues = &value;
    VkResult vr = device_->Dp().vkWaitSemaphores(device_->GetVkDevice(), &wi, timeoutNs);
    return VkResultToRhi(vr, "vkWaitSemaphores");
}

// ============================================================================
// VulkanQueue
// ============================================================================
namespace {

bool HasSatisfyingWaitToken(std::span<const SubmissionToken> waitTokens,
                            const VulkanQueue* targetQueue, FenceValue needValue) {
    if (!targetQueue) return false;
    for (const auto& t : waitTokens) {
        if (t.queueId == targetQueue->GetQueueId() && t.value >= needValue) {
            return true;
        }
    }
    return false;
}

VkFlags BuildVkAsBuildFlagsCmd(bool allowUpdate, bool allowCompaction,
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

VulkanQueue::VulkanQueue(VulkanDevice* device, QueueType type, uint32_t queueId,
                         uint32_t familyIndex, VkFlags queueFlags, VkQueue queue,
                         VkSemaphore timelineSem)
    : device_(device),
      type_(type),
      queueId_(queueId),
      familyIndex_(familyIndex),
      queueFlags_(queueFlags),
      queue_(queue),
      fence_(device, timelineSem) {}

VulkanQueue::~VulkanQueue() = default;

Result VulkanQueue::WaitIdle() {
    if (device_->IsShutdown()) return Result::Failure(ErrorCode::InvalidState);
    VkResult vr = device_->Dp().vkQueueWaitIdle(queue_);
    return VkResultToRhi(vr, "vkQueueWaitIdle");
}

Result VulkanQueue::Submit(const SubmitDesc& desc, SubmissionToken* out) {
    if (out) *out = {};
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;

    std::lock_guard<std::mutex> submitLock(submitMutex_);
    const auto& dp = device_->Dp();
    const auto& caps = device_->GetCaps();

    auto filterStages = [&](VkFlags64 s) -> VkFlags64 {
        if (s == 0) return 0;
        VkFlags64 m = s;
        if (!caps.meshShader) {
            m &= ~(VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
                   VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT);
        } else if (!caps.taskShader) {
            m &= ~VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT;
        }
        if (!caps.rayTracing) {
            m &= ~VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
        }
        if (!caps.rayTracing && !caps.rayQuery) {
            m &= ~VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        }
        if ((queueFlags_ & VK_QUEUE_GRAPHICS_BIT) == 0) {
            m &= ~(VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
                   VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                   VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                   VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                   VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                   VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                   VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                   VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
                   VK_PIPELINE_STAGE_2_RESOLVE_BIT);
        }
        if ((queueFlags_ & VK_QUEUE_COMPUTE_BIT) == 0) {
            m &= ~(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                   VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR |
                   VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
        }
        if ((queueFlags_ & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == 0) {
            m &= ~VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        }
        if (m == 0) {
            return (queueFlags_ & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != 0
                       ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                       : VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        }
        return m;
    };

    auto filterAccess = [&](VkFlags64 a) -> VkFlags64 {
        if (a == 0) return 0;
        VkFlags64 m = a;
        if (!caps.rayTracing) {
            m &= ~VK_ACCESS_2_SHADER_BINDING_TABLE_READ_BIT_KHR;
        }
        if (!caps.rayTracing && !caps.rayQuery) {
            m &= ~(VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
        }
        if ((queueFlags_ & VK_QUEUE_GRAPHICS_BIT) == 0) {
            m &= ~(VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
                   VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                   VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        }
        if ((queueFlags_ & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == 0) {
            m &= ~(VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT |
                   VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
        }
        return m;
    };

    // 1. 收集 waitTokens（队列时间线 semaphore + SwapChain 二元 semaphore）
    std::vector<VkSemaphoreSubmitInfo> waitSems;
    for (const auto& tok : desc.waitTokens) {
        if (device_->IsIssuedQueueSubmitToken(tok)) {
            VulkanQueue* wq = device_->FindQueueById(tok.queueId);
            if (wq == this && tok.value > fence_.GetLastSignaledValue()) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "Self-dependency waitToken on future value");
            }
            VkSemaphoreSubmitInfo ssi{};
            ssi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            ssi.semaphore = wq->GetVulkanFence().GetVkSemaphore();
            ssi.value = tok.value;
            ssi.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            waitSems.push_back(ssi);
        } else {
            VkSemaphore binSem = device_->ConsumeSwapChainBinarySemaphore(tok);
            if (!binSem) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Unrecognized or already consumed waitToken");
            }
            VkSemaphoreSubmitInfo ssi{};
            ssi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            ssi.semaphore = binSem;
            ssi.value = 0;
            ssi.stageMask = filterStages(VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            waitSems.push_back(ssi);
        }
    }

    // 2. 校验 CommandList 状态与自动/手动屏障一致性（C-15）
    std::vector<VulkanCommandList*> lists;
    std::optional<bool> batchAuto;
    for (CommandList* raw : desc.commandLists) {
        auto* cl = dynamic_cast<VulkanCommandList*>(raw);
        if (!cl) return Result::Failure(ErrorCode::InvalidArgument, "Null or foreign CommandList");
        if (cl->GetLevel() != CommandListLevel::Primary) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Secondary CommandList cannot be submitted directly to Queue");
        }
        if (cl->GetState() == CommandListState::Submitted) {
            return Result::Failure(ErrorCode::AlreadyInUse, "CommandList already Submitted");
        }
        if (cl->GetState() != CommandListState::Executable) {
            return Result::Failure(ErrorCode::ValidationFailed, "CommandList not Executable");
        }
        if (cl->GetQueueType() != type_) {
            return Result::Failure(ErrorCode::ValidationFailed, "CommandList queueType mismatch");
        }
        if (cl->HasRecordingError()) {
            return Result::Failure(ErrorCode::ValidationFailed, cl->LastRecordingError());
        }
        if (!batchAuto.has_value()) batchAuto = cl->IsAutomaticBarriers();
        else if (*batchAuto != cl->IsAutomaticBarriers()) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Cannot mix automatic and manual barrier CommandLists");
        }
        lists.push_back(cl);
    }

    // 3. 预验证 C-37 瞬态纹理首次 LoadOp::Load 与 AS 构建水位依赖（支持 C-47 失败原子回滚）
    std::lock_guard<std::mutex> stateLock(device_->stateMutex_);
    auto stagedStates = device_->globalStates_;
    auto stagedTransientInit = device_->transientInitializedSubresources_;
    auto stagedPendingBlas = device_->pendingBlasWritesPerQueue_[queueId_ % kMaxQueues];
    FenceValue nextVal = fence_.GetLastSignaledValue() + 1;

    struct AsRollbackEntry {
        Handle<AccelerationStructure> h;
        VulkanQueue* prevInitQ = nullptr;
        FenceValue prevInitV = 0;
        VulkanQueue* prevLastQ = nullptr;
        FenceValue prevLastV = 0;
        uint32_t prevBuiltInstances = 0;
        bool prevClonedNoInput = false;
        std::vector<VkAccelerationStructureObj::GeomSignature> prevGeomSigs;
        std::vector<GeometryDesc> prevLastGeoms;
        Handle<Buffer> prevLastInstBuf;
        uint64_t prevLastInstOff = 0;
    };
    std::vector<AsRollbackEntry> asRollbacks;
    auto saveAsForRollback = [&](Handle<AccelerationStructure> h,
                                 const VkAccelerationStructureObj& a) {
        for (const auto& e : asRollbacks) {
            if (e.h == h) return;
        }
        asRollbacks.push_back(AsRollbackEntry{
            h, a.initialBuildQueue, a.initialBuildValue, a.lastWriteQueue, a.lastWriteValue,
            a.builtInstanceCount, a.clonedWithoutInputBuffers, a.geomSigs, a.lastGeometries,
            a.lastInstanceBuffer, a.lastInstanceOffset});
    };
    auto rollbackAs = [&]() {
        for (const auto& e : asRollbacks) {
            if (auto* a = device_->accelStructs_.Get(e.h, device_->GetId())) {
                a->initialBuildQueue = e.prevInitQ;
                a->initialBuildValue = e.prevInitV;
                a->lastWriteQueue = e.prevLastQ;
                a->lastWriteValue = e.prevLastV;
                a->builtInstanceCount = e.prevBuiltInstances;
                a->clonedWithoutInputBuffers = e.prevClonedNoInput;
                a->geomSigs = e.prevGeomSigs;
                a->lastGeometries = e.prevLastGeoms;
                a->lastInstanceBuffer = e.prevLastInstBuf;
                a->lastInstanceOffset = e.prevLastInstOff;
            }
        }
    };

    auto markTransientTexInit = [&](Handle<Texture> th, uint32_t baseMip, uint32_t mipCnt,
                                    uint32_t baseLayer, uint32_t layerCnt) {
        auto* t = device_->textures_.Get(th, device_->GetId());
        if (!t || !t->isTransient) return;
        uint32_t mc = std::max<uint32_t>(1u, mipCnt);
        uint32_t lc = std::max<uint32_t>(1u, layerCnt);
        for (uint32_t m = 0; m < mc; ++m) {
            for (uint32_t l = 0; l < lc; ++l) {
                stagedTransientInit.insert(
                    VulkanDevice::TransientSubresourceKey{th.index, baseMip + m, baseLayer + l});
            }
        }
    };
    auto checkTransientLoadAllowed = [&](Handle<TextureView> tvh, LoadOp op) -> bool {
        auto* tv = device_->textureViews_.Get(tvh, device_->GetId());
        if (!tv) return true;
        auto* t = device_->textures_.Get(tv->texture, device_->GetId());
        if (!t || !t->isTransient) return true;
        if (op == LoadOp::Load) {
            VulkanDevice::TransientSubresourceKey tk{tv->texture.index, tv->baseMip,
                                                     tv->baseArrayLayer};
            if (stagedTransientInit.count(tk) == 0) return false;
        } else {
            markTransientTexInit(tv->texture, tv->baseMip, tv->mipCount, tv->baseArrayLayer,
                                 tv->arrayLayerCount);
        }
        return true;
    };

    for (VulkanCommandList* cl : lists) {
        for (const auto& cmd : cl->GetCommands()) {
            if (cmd.type == VkIrCommand::Type::BeginRenderPass) {
                for (const auto& ca : cmd.passColors) {
                    if (!checkTransientLoadAllowed(ca.view, ca.loadOp)) {
                        rollbackAs();
                        const char* msg =
                            "Transient aliased resource forbids LoadOp::Load on initial use (C-37)";
                        device_->GetDebugLayer()->ReportMessage(Severity::Error, "validation", msg);
                        return Result::Failure(ErrorCode::ValidationFailed, msg);
                    }
                    if (ca.resolveView.IsValid()) {
                        (void)checkTransientLoadAllowed(ca.resolveView, LoadOp::DontCare);
                    }
                }
                if (cmd.hasPassDepth) {
                    if (!checkTransientLoadAllowed(cmd.passDepth.view, cmd.passDepth.loadOp)) {
                        rollbackAs();
                        const char* msg =
                            "Transient aliased resource forbids LoadOp::Load on initial use (C-37)";
                        device_->GetDebugLayer()->ReportMessage(Severity::Error, "validation", msg);
                        return Result::Failure(ErrorCode::ValidationFailed, msg);
                    }
                    if (cmd.passDepth.resolveView.IsValid()) {
                        (void)checkTransientLoadAllowed(cmd.passDepth.resolveView,
                                                        LoadOp::DontCare);
                    }
                }
            } else if (cmd.type == VkIrCommand::Type::ClearRenderTarget ||
                       cmd.type == VkIrCommand::Type::ClearDepthStencil) {
                (void)checkTransientLoadAllowed(cmd.viewA, LoadOp::Clear);
            } else if (cmd.type == VkIrCommand::Type::CopyTexture) {
                markTransientTexInit(cmd.copyTex.dst, cmd.copyTex.dstRange.baseMip, 1,
                                     cmd.copyTex.dstRange.baseArrayLayer, 1);
            } else if (cmd.type == VkIrCommand::Type::CopyBufferToTexture) {
                markTransientTexInit(cmd.copyBufTex.texture, cmd.copyBufTex.range.baseMip, 1,
                                     cmd.copyBufTex.range.baseArrayLayer, 1);
            } else if (cmd.type == VkIrCommand::Type::ResolveTexture) {
                markTransientTexInit(cmd.resolveTex.dst, cmd.resolveTex.dstRange.baseMip, 1,
                                     cmd.resolveTex.dstRange.baseArrayLayer, 1);
            } else if (cmd.type == VkIrCommand::Type::BuildAccelerationStructure) {
                auto* dst = device_->accelStructs_.Get(cmd.asDst, device_->GetId());
                if (!dst) {
                    rollbackAs();
                    return Result::Failure(ErrorCode::StaleHandle, "AS handle stale at Submit");
                }
                if (cmd.asBuildMode == AccelerationStructureBuildMode::Update) {
                    if (dst->lastWriteQueue == nullptr || dst->lastWriteValue == 0) {
                        rollbackAs();
                        return Result::Failure(ErrorCode::InvalidState,
                                               "Cannot Update AS that has never been Built/Cloned");
                    }
                    if (dst->clonedWithoutInputBuffers &&
                        ((dst->type == AccelerationStructureType::BottomLevel &&
                          cmd.asGeometries.empty()) ||
                         (dst->type == AccelerationStructureType::TopLevel &&
                          !cmd.bufA.IsValid()))) {
                        rollbackAs();
                        return Result::Failure(ErrorCode::InvalidArgument,
                                               "First Update on Cloned AS requires explicit inputs");
                    }
                }
                saveAsForRollback(cmd.asDst, *dst);
                if (dst->initialBuildQueue == nullptr) {
                    dst->initialBuildQueue = this;
                    dst->initialBuildValue = nextVal;
                }
                dst->lastWriteQueue = this;
                dst->lastWriteValue = nextVal;
                dst->clonedWithoutInputBuffers = false;
                if (dst->type == AccelerationStructureType::TopLevel && cmd.u32A > 0) {
                    dst->builtInstanceCount = cmd.u32A;
                    dst->lastInstanceBuffer = cmd.bufA;
                    dst->lastInstanceOffset = cmd.offsetA;
                }
                if (dst->type == AccelerationStructureType::BottomLevel &&
                    !cmd.asGeometries.empty()) {
                    dst->lastGeometries = cmd.asGeometries;
                    for (size_t gi = 0; gi < cmd.asGeometries.size() && gi < dst->geomSigs.size();
                         ++gi) {
                        if (cmd.asGeometries[gi].kind == GeometryDesc::Kind::Triangles) {
                            dst->geomSigs[gi].builtVertexCount =
                                cmd.asGeometries[gi].triangles.vertexCount;
                            dst->geomSigs[gi].builtIndexCount =
                                cmd.asGeometries[gi].triangles.indexCount;
                        } else {
                            dst->geomSigs[gi].builtAabbCount = cmd.asGeometries[gi].aabbs.count;
                        }
                    }
                }
            } else if (cmd.type == VkIrCommand::Type::CopyAccelerationStructure) {
                auto* dst = device_->accelStructs_.Get(cmd.asDst, device_->GetId());
                auto* src = device_->accelStructs_.Get(cmd.asSrc, device_->GetId());
                if (!dst || !src) {
                    rollbackAs();
                    return Result::Failure(ErrorCode::StaleHandle, "AS handle stale in CopyAS");
                }
                bool srcReady =
                    (src->lastWriteQueue != nullptr && src->lastWriteValue != 0) &&
                    (src->lastWriteQueue == this ||
                     src->lastWriteQueue->GetCompletedValue() >= src->lastWriteValue ||
                     HasSatisfyingWaitToken(desc.waitTokens, src->lastWriteQueue,
                                            src->lastWriteValue));
                if (!srcReady) {
                    rollbackAs();
                    return Result::Failure(
                        ErrorCode::ValidationFailed,
                        "CopyAccelerationStructure src AS not built or missing waitToken");
                }
                saveAsForRollback(cmd.asDst, *dst);
                if (cmd.asCopyMode == AccelerationStructureCopyMode::Clone) {
                    dst->geomSigs = src->geomSigs;
                    dst->builtInstanceCount = src->builtInstanceCount;
                    dst->clonedWithoutInputBuffers = true;
                } else if (cmd.asCopyMode == AccelerationStructureCopyMode::Compact) {
                    uint64_t csz = src->cachedCompactedSize.load(std::memory_order_acquire);
                    if (csz > 0) dst->sizeBytes = csz;
                }
                if (dst->initialBuildQueue == nullptr) {
                    dst->initialBuildQueue = this;
                    dst->initialBuildValue = nextVal;
                }
                dst->lastWriteQueue = this;
                dst->lastWriteValue = nextVal;
            } else if (cmd.type == VkIrCommand::Type::SetBindingSet) {
                if (auto* bs = device_->bindingSets_.Get(cmd.bindingSet, device_->GetId())) {
                    for (const auto& item : bs->items) {
                        if (item.accelerationStructure.IsValid()) {
                            auto* asObj = device_->accelStructs_.Get(item.accelerationStructure,
                                                                     device_->GetId());
                            if (!asObj) {
                                rollbackAs();
                                return Result::Failure(ErrorCode::StaleHandle,
                                                       "TLAS in BindingSet is stale");
                            }
                            bool okRef =
                                (asObj->lastWriteQueue != nullptr &&
                                 asObj->lastWriteValue != 0) &&
                                (asObj->lastWriteQueue == this ||
                                 asObj->lastWriteQueue->GetCompletedValue() >=
                                     asObj->lastWriteValue ||
                                 HasSatisfyingWaitToken(desc.waitTokens, asObj->lastWriteQueue,
                                                        asObj->lastWriteValue));
                            if (!okRef) {
                                rollbackAs();
                                return Result::Failure(
                                    ErrorCode::ValidationFailed,
                                    "TLAS referenced without prior Build or cross-queue waitToken");
                            }
                        }
                    }
                }
            }
        }
    }

    // 4. 两阶段 IR Finalize 到真实 VkCommandBuffer + 批合并 vkCmdPipelineBarrier2
    std::vector<VkCommandBufferSubmitInfo> cmdInfos;
    VkSemaphore presentRenderFinishedSem = VK_NULL_HANDLE;
    uint64_t barrierCount = 0;
    uint64_t drawCount = 0;
    uint64_t dispatchCount = 0;

    for (VulkanCommandList* cl : lists) {
        VkCommandBuffer cb = cl->GetVkCommandBuffer();
        const bool isAuto = cl->IsAutomaticBarriers();

        VkResult vr = dp.vkResetCommandBuffer(cb, 0);
        if (vr != VK_SUCCESS) {
            rollbackAs();
            return VkResultToRhi(vr, "vkResetCommandBuffer");
        }

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vr = dp.vkBeginCommandBuffer(cb, &bi);
        if (vr != VK_SUCCESS) {
            rollbackAs();
            return VkResultToRhi(vr, "vkBeginCommandBuffer");
        }

        std::vector<VkMemoryBarrier2> pendingMemBarriers;
        std::vector<VkBufferMemoryBarrier2> pendingBufBarriers;
        std::vector<VkImageMemoryBarrier2> pendingImgBarriers;

        auto flushBatchedBarriers = [&]() {
            if (pendingMemBarriers.empty() && pendingBufBarriers.empty() &&
                pendingImgBarriers.empty()) {
                return;
            }
            VkDependencyInfo di{};
            di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            di.memoryBarrierCount = static_cast<uint32_t>(pendingMemBarriers.size());
            di.pMemoryBarriers = pendingMemBarriers.empty() ? nullptr : pendingMemBarriers.data();
            di.bufferMemoryBarrierCount = static_cast<uint32_t>(pendingBufBarriers.size());
            di.pBufferMemoryBarriers =
                pendingBufBarriers.empty() ? nullptr : pendingBufBarriers.data();
            di.imageMemoryBarrierCount = static_cast<uint32_t>(pendingImgBarriers.size());
            di.pImageMemoryBarriers =
                pendingImgBarriers.empty() ? nullptr : pendingImgBarriers.data();
            dp.vkCmdPipelineBarrier2(cb, &di);
            barrierCount += pendingMemBarriers.size() + pendingBufBarriers.size() +
                            pendingImgBarriers.size();
            pendingMemBarriers.clear();
            pendingBufBarriers.clear();
            pendingImgBarriers.clear();
        };

        auto emitGlobalAsBarrierIfPending = [&]() {
            if (!isAuto || stagedPendingBlas.empty()) return;
            VkMemoryBarrier2 mb{};
            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            mb.srcStageMask = filterStages(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
            mb.srcAccessMask = filterAccess(VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
            mb.dstStageMask = filterStages(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                           VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR |
                                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
            mb.dstAccessMask = filterAccess(VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
            pendingMemBarriers.push_back(mb);
            for (uint32_t slot : stagedPendingBlas) {
                stagedStates[{2, slot, 0, 0, queueId_}] = {
                    ResourceState::AccelerationStructureRead, false};
            }
            stagedPendingBlas.clear();
            flushBatchedBarriers();
        };

        auto queueBufferTransition = [&](Handle<Buffer> bh, ResourceState target, bool isWrite) {
            if (!isAuto) return;
            auto* b = device_->buffers_.Get(bh, device_->GetId());
            if (!b) return;
            VulkanDevice::StateKey key{0, bh.index, 0, 0, queueId_};
            auto it = stagedStates.find(key);
            ResourceState cur =
                (it != stagedStates.end()) ? it->second.state : ResourceState::Undefined;
            bool prevW = (it != stagedStates.end()) ? it->second.lastWasWrite : false;
            if (cur != target || prevW || isWrite) {
                auto srcM = ToVkStateMapping(cur);
                auto dstM = ToVkStateMapping(target);
                const bool needAliasBarrier = (cur == ResourceState::Undefined && b->isAliasedReuse);
                if (needAliasBarrier) {
                    VkMemoryBarrier2 amb{};
                    amb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                    amb.srcStageMask = filterStages(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
                    amb.srcAccessMask = filterAccess(VK_ACCESS_2_MEMORY_WRITE_BIT);
                    amb.dstStageMask = filterStages(dstM.stageMask);
                    amb.dstAccessMask = filterAccess(dstM.accessMask | VK_ACCESS_2_MEMORY_READ_BIT |
                                                     VK_ACCESS_2_MEMORY_WRITE_BIT);
                    pendingMemBarriers.push_back(amb);
                }
                VkBufferMemoryBarrier2 bmb{};
                bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
                bmb.srcStageMask = filterStages(needAliasBarrier ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                                                                 : srcM.stageMask);
                bmb.srcAccessMask =
                    filterAccess(needAliasBarrier ? VK_ACCESS_2_MEMORY_WRITE_BIT : srcM.accessMask);
                bmb.dstStageMask = filterStages(dstM.stageMask);
                bmb.dstAccessMask = filterAccess(dstM.accessMask);
                bmb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                bmb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                bmb.buffer = b->buffer;
                bmb.offset = 0;
                bmb.size = VK_WHOLE_SIZE;
                pendingBufBarriers.push_back(bmb);
            }
            stagedStates[key] = {target, isWrite};
        };

        auto queueImageTransition = [&](Handle<Texture> th, uint32_t baseMip, uint32_t mipCnt,
                                        uint32_t baseLayer, uint32_t layerCnt, TextureAspect aspect,
                                        ResourceState target, bool isWrite) {
            if (!isAuto) return;
            auto* t = device_->textures_.Get(th, device_->GetId());
            if (!t) return;
            VulkanDevice::StateKey key{1, th.index, baseMip, baseLayer, queueId_};
            auto it = stagedStates.find(key);
            ResourceState cur =
                (it != stagedStates.end()) ? it->second.state : ResourceState::Undefined;
            bool prevW = (it != stagedStates.end()) ? it->second.lastWasWrite : false;
            if (cur != target || prevW || isWrite) {
                auto srcM = ToVkStateMapping(cur);
                auto dstM = ToVkStateMapping(target);
                const bool needAliasBarrier = (cur == ResourceState::Undefined && t->isAliasedReuse);
                if (needAliasBarrier) {
                    VkMemoryBarrier2 amb{};
                    amb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                    amb.srcStageMask = filterStages(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
                    amb.srcAccessMask = filterAccess(VK_ACCESS_2_MEMORY_WRITE_BIT);
                    amb.dstStageMask = filterStages(dstM.stageMask);
                    amb.dstAccessMask = filterAccess(dstM.accessMask | VK_ACCESS_2_MEMORY_READ_BIT |
                                                     VK_ACCESS_2_MEMORY_WRITE_BIT);
                    pendingMemBarriers.push_back(amb);
                }
                VkImageMemoryBarrier2 imb{};
                imb.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                imb.srcStageMask = filterStages(needAliasBarrier ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                                                                 : srcM.stageMask);
                imb.srcAccessMask =
                    filterAccess(needAliasBarrier ? VK_ACCESS_2_MEMORY_WRITE_BIT : srcM.accessMask);
                imb.dstStageMask = filterStages(dstM.stageMask);
                imb.dstAccessMask = filterAccess(dstM.accessMask);
                imb.oldLayout = srcM.layout;
                imb.newLayout = dstM.layout;
                imb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                imb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                imb.image = t->image;
                imb.subresourceRange.aspectMask = ToVkImageAspect(t->info.format, aspect);
                imb.subresourceRange.baseMipLevel = baseMip;
                imb.subresourceRange.levelCount = mipCnt;
                imb.subresourceRange.baseArrayLayer = baseLayer;
                imb.subresourceRange.layerCount = layerCnt;
                pendingImgBarriers.push_back(imb);
            }
            stagedStates[key] = {target, isWrite};
        };

        auto emitBufferTransition = [&](Handle<Buffer> bh, ResourceState target, bool isWrite) {
            queueBufferTransition(bh, target, isWrite);
            flushBatchedBarriers();
        };

        auto emitImageTransition = [&](Handle<Texture> th, uint32_t baseMip, uint32_t mipCnt,
                                       uint32_t baseLayer, uint32_t layerCnt, TextureAspect aspect,
                                       ResourceState target, bool isWrite) {
            queueImageTransition(th, baseMip, mipCnt, baseLayer, layerCnt, aspect, target, isWrite);
            flushBatchedBarriers();
        };

        auto queueBindingSetTransitions = [&](Handle<BindingSet> bsh) {
            if (!isAuto) return;
            auto* bs = device_->bindingSets_.Get(bsh, device_->GetId());
            if (!bs) return;
            auto* bl = device_->bindingLayouts_.Get(bs->layout, device_->GetId());
            if (!bl) return;
            for (const auto& item : bs->items) {
                const BindingLayoutItem* li = nullptr;
                for (const auto& cand : bl->items) {
                    if (cand.binding == item.binding) {
                        li = &cand;
                        break;
                    }
                }
                if (!li) continue;
                switch (li->type) {
                    case BindingType::UniformBuffer:
                        queueBufferTransition(item.buffer, ResourceState::ConstantBuffer, false);
                        break;
                    case BindingType::ReadOnlyStorageBuffer:
                        if (item.bufferView.IsValid()) {
                            if (auto* bv = device_->bufferViews_.Get(item.bufferView,
                                                                     device_->GetId())) {
                                queueBufferTransition(bv->buffer, ResourceState::StorageRead,
                                                      false);
                            }
                        } else {
                            queueBufferTransition(item.buffer, ResourceState::StorageRead, false);
                        }
                        break;
                    case BindingType::StorageBuffer:
                        if (item.bufferView.IsValid()) {
                            if (auto* bv = device_->bufferViews_.Get(item.bufferView,
                                                                     device_->GetId())) {
                                queueBufferTransition(bv->buffer, ResourceState::StorageReadWrite,
                                                      true);
                            }
                        } else {
                            queueBufferTransition(item.buffer, ResourceState::StorageReadWrite,
                                                  true);
                        }
                        break;
                    case BindingType::SampledTexture:
                    case BindingType::CombinedTextureSampler:
                        if (auto* tv =
                                device_->textureViews_.Get(item.textureView, device_->GetId())) {
                            queueImageTransition(tv->texture, tv->baseMip, tv->mipCount,
                                                 tv->baseArrayLayer, tv->arrayLayerCount,
                                                 tv->aspect, ResourceState::ShaderRead, false);
                        }
                        break;
                    case BindingType::StorageTexture:
                        if (auto* tv =
                                device_->textureViews_.Get(item.textureView, device_->GetId())) {
                            queueImageTransition(tv->texture, tv->baseMip, tv->mipCount,
                                                 tv->baseArrayLayer, tv->arrayLayerCount,
                                                 tv->aspect, ResourceState::StorageReadWrite, true);
                        }
                        break;
                    case BindingType::AccelerationStructure:
                        emitGlobalAsBarrierIfPending();
                        break;
                    default:
                        break;
                }
            }
        };

        auto queueBindlessHeapTransitions = [&](Handle<BindlessHeap> bhh) {
            if (!isAuto) return;
            auto* heap = device_->bindlessHeaps_.Get(bhh, device_->GetId());
            if (!heap) return;
            std::vector<Handle<TextureView>> sampledViews;
            std::vector<Handle<TextureView>> storageViews;
            std::vector<Handle<Buffer>> storageBuffers;
            heap->CollectWrittenResources(sampledViews, storageViews, storageBuffers);
            for (auto vh : sampledViews) {
                if (auto* tv = device_->textureViews_.Get(vh, device_->GetId())) {
                    queueImageTransition(tv->texture, tv->baseMip, tv->mipCount, tv->baseArrayLayer,
                                         tv->arrayLayerCount, tv->aspect, ResourceState::ShaderRead,
                                         false);
                }
            }
            for (auto vh : storageViews) {
                if (auto* tv = device_->textureViews_.Get(vh, device_->GetId())) {
                    queueImageTransition(tv->texture, tv->baseMip, tv->mipCount, tv->baseArrayLayer,
                                         tv->arrayLayerCount, tv->aspect,
                                         ResourceState::StorageReadWrite, true);
                }
            }
            for (auto bh : storageBuffers) {
                queueBufferTransition(bh, ResourceState::StorageReadWrite, true);
            }
        };

        VkPipelineBindPoint activeBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        Handle<PipelineLayout> activeLayout{};
        Extent2D currentPassExtent{0, 0};
        bool insideRendering = false;
        const auto& cmds = cl->GetCommands();

        for (size_t cmdIdx = 0; cmdIdx < cmds.size(); ++cmdIdx) {
            const auto& cmd = cmds[cmdIdx];
            switch (cmd.type) {
                case VkIrCommand::Type::SetPipeline: {
                    if (auto* p = device_->pipelines_.Get(cmd.pipeline, device_->GetId())) {
                        activeBindPoint = (p->entry->type == PipelineType::Compute)
                                              ? VK_PIPELINE_BIND_POINT_COMPUTE
                                              : VK_PIPELINE_BIND_POINT_GRAPHICS;
                        activeLayout = p->entry->layout;
                        dp.vkCmdBindPipeline(cb, activeBindPoint, p->entry->pipeline);
                    }
                    break;
                }
                case VkIrCommand::Type::SetRayTracingPipeline: {
                    if (auto* rt = device_->rtPipelines_.Get(cmd.rtPipeline, device_->GetId())) {
                        activeBindPoint = VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR;
                        activeLayout = rt->layout;
                        dp.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR,
                                             rt->pipeline);
                    }
                    break;
                }
                case VkIrCommand::Type::SetBindingSet: {
                    if (!insideRendering) {
                        queueBindingSetTransitions(cmd.bindingSet);
                        flushBatchedBarriers();
                    }
                    auto* bs = device_->bindingSets_.Get(cmd.bindingSet, device_->GetId());
                    auto* pl = device_->pipelineLayouts_.Get(activeLayout, device_->GetId());
                    if (bs && pl) {
                        dp.vkCmdBindDescriptorSets(cb, activeBindPoint, pl->layout, cmd.u32A, 1,
                                                   &bs->set, 0, nullptr);
                    }
                    break;
                }
                case VkIrCommand::Type::SetBindlessHeap: {
                    if (!insideRendering) {
                        queueBindlessHeapTransitions(cmd.bindlessHeap);
                        flushBatchedBarriers();
                    }
                    auto* heap = device_->bindlessHeaps_.Get(cmd.bindlessHeap, device_->GetId());
                    auto* pl = device_->pipelineLayouts_.Get(activeLayout, device_->GetId());
                    if (heap && pl && cmd.u32A < pl->bindingLayouts.size()) {
                        auto* bl = device_->bindingLayouts_.Get(pl->bindingLayouts[cmd.u32A],
                                                                device_->GetId());
                        if (bl && bl->isBindlessLayout) {
                            VkDescriptorSet dset = heap->GetOrCreateDescriptorSet(
                                cmd.u32B, bl->bindlessStageFlags, bl->layout);
                            if (dset) {
                                dp.vkCmdBindDescriptorSets(cb, activeBindPoint, pl->layout,
                                                           cmd.u32A, 1, &dset, 0, nullptr);
                            }
                        }
                    }
                    break;
                }
                case VkIrCommand::Type::SetPushConstants: {
                    if (auto* pl = device_->pipelineLayouts_.Get(activeLayout, device_->GetId())) {
                        if (!cmd.pushData.empty()) {
                            dp.vkCmdPushConstants(cb, pl->layout, pl->pushConstantStages, cmd.u32A,
                                                  static_cast<uint32_t>(cmd.pushData.size()),
                                                  cmd.pushData.data());
                        }
                    }
                    break;
                }
                case VkIrCommand::Type::SetVertexBuffer: {
                    if (!insideRendering) {
                        emitBufferTransition(cmd.bufA, ResourceState::VertexBuffer, false);
                    }
                    if (auto* b = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                        VkDeviceSize off = cmd.offsetA;
                        dp.vkCmdBindVertexBuffers(cb, cmd.u32A, 1, &b->buffer, &off);
                    }
                    break;
                }
                case VkIrCommand::Type::SetIndexBuffer: {
                    if (!insideRendering) {
                        emitBufferTransition(cmd.bufA, ResourceState::IndexBuffer, false);
                    }
                    if (auto* b = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                        VkIndexType it = (cmd.u32A == static_cast<uint32_t>(IndexFormat::UInt16))
                                             ? VK_INDEX_TYPE_UINT16
                                             : VK_INDEX_TYPE_UINT32;
                        dp.vkCmdBindIndexBuffer(cb, b->buffer, cmd.offsetA, it);
                    }
                    break;
                }
                case VkIrCommand::Type::SetViewport: {
                    VkViewport vp{};
                    vp.x = cmd.viewport.x;
                    vp.y = cmd.viewport.y + cmd.viewport.height;
                    vp.width = cmd.viewport.width;
                    vp.height = -cmd.viewport.height;
                    vp.minDepth = cmd.viewport.minDepth;
                    vp.maxDepth = cmd.viewport.maxDepth;
                    dp.vkCmdSetViewport(cb, 0, 1, &vp);
                    break;
                }
                case VkIrCommand::Type::SetScissor: {
                    VkRect2D sc{{cmd.scissor.x, cmd.scissor.y},
                                {cmd.scissor.width, cmd.scissor.height}};
                    dp.vkCmdSetScissor(cb, 0, 1, &sc);
                    break;
                }
                case VkIrCommand::Type::SetStencilReference: {
                    dp.vkCmdSetStencilReference(cb, 3u, cmd.u32A);
                    break;
                }
                case VkIrCommand::Type::SetBlendConstants: {
                    dp.vkCmdSetBlendConstants(cb, cmd.blendConstants);
                    break;
                }
                case VkIrCommand::Type::BeginRenderPass: {
                    for (size_t look = cmdIdx + 1; look < cmds.size(); ++look) {
                        const auto& sub = cmds[look];
                        if (sub.type == VkIrCommand::Type::EndRenderPass) break;
                        if (sub.type == VkIrCommand::Type::SetVertexBuffer) {
                            queueBufferTransition(sub.bufA, ResourceState::VertexBuffer, false);
                        } else if (sub.type == VkIrCommand::Type::SetIndexBuffer) {
                            queueBufferTransition(sub.bufA, ResourceState::IndexBuffer, false);
                        } else if (sub.type == VkIrCommand::Type::DrawIndirect ||
                                   sub.type == VkIrCommand::Type::DrawIndexedIndirect ||
                                   sub.type == VkIrCommand::Type::DispatchMeshIndirect) {
                            queueBufferTransition(sub.bufA, ResourceState::IndirectArgument, false);
                        } else if (sub.type == VkIrCommand::Type::DrawIndexedIndirectCount) {
                            queueBufferTransition(sub.bufA, ResourceState::IndirectArgument, false);
                            queueBufferTransition(sub.bufB, ResourceState::IndirectArgument, false);
                        } else if (sub.type == VkIrCommand::Type::SetBindingSet) {
                            queueBindingSetTransitions(sub.bindingSet);
                        } else if (sub.type == VkIrCommand::Type::SetBindlessHeap) {
                            queueBindlessHeapTransitions(sub.bindlessHeap);
                        }
                    }

                    std::vector<VkRenderingAttachmentInfo> colorAtts;
                    VkRenderingAttachmentInfo depthAtt{};
                    bool hasDepth = false;
                    bool hasStencil = false;
                    Extent2D ext{0, 0};

                    for (const auto& ca : cmd.passColors) {
                        auto* tv = device_->textureViews_.Get(ca.view, device_->GetId());
                        if (!tv) continue;
                        auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
                        if (tex && ext.width == 0) {
                            ext = {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                                   std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)};
                        }
                        queueImageTransition(tv->texture, tv->baseMip, 1, tv->baseArrayLayer,
                                             tv->arrayLayerCount, tv->aspect,
                                             ResourceState::RenderTarget, true);

                        VkRenderingAttachmentInfo rai{};
                        rai.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                        rai.imageView = tv->view;
                        rai.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                        rai.loadOp = ToVkLoadOp(ca.loadOp);
                        rai.storeOp = ToVkStoreOp(ca.storeOp, false);
                        rai.clearValue.color.float32[0] = ca.clear.color.r;
                        rai.clearValue.color.float32[1] = ca.clear.color.g;
                        rai.clearValue.color.float32[2] = ca.clear.color.b;
                        rai.clearValue.color.float32[3] = ca.clear.color.a;
                        if (ca.resolveView.IsValid()) {
                            if (auto* rtv =
                                    device_->textureViews_.Get(ca.resolveView, device_->GetId())) {
                                queueImageTransition(rtv->texture, rtv->baseMip, 1,
                                                     rtv->baseArrayLayer, rtv->arrayLayerCount,
                                                     rtv->aspect, ResourceState::RenderTarget,
                                                     true);
                                rai.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
                                rai.resolveImageView = rtv->view;
                                rai.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            }
                        }
                        colorAtts.push_back(rai);
                    }
                    if (cmd.hasPassDepth) {
                        if (auto* tv =
                                device_->textureViews_.Get(cmd.passDepth.view, device_->GetId())) {
                            auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
                            if (tex && ext.width == 0) {
                                ext = {
                                    std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                                    std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)};
                            }
                            FormatInfo dfi = GetStaticFormatInfo(tv->format, TextureAspect::All);
                            hasStencil = dfi.stencil;
                            ResourceState dstSt = cmd.passDepth.readOnly
                                                      ? ResourceState::DepthRead
                                                      : ResourceState::DepthReadWrite;
                            queueImageTransition(tv->texture, tv->baseMip, 1, tv->baseArrayLayer,
                                                 tv->arrayLayerCount, tv->aspect, dstSt,
                                                 !cmd.passDepth.readOnly);
                            depthAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                            depthAtt.imageView = tv->view;
                            depthAtt.imageLayout =
                                cmd.passDepth.readOnly
                                    ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                    : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                            depthAtt.loadOp = ToVkLoadOp(cmd.passDepth.loadOp);
                            depthAtt.storeOp =
                                ToVkStoreOp(cmd.passDepth.storeOp, cmd.passDepth.readOnly);
                            depthAtt.clearValue.depthStencil.depth = cmd.passDepth.clear.depth;
                            depthAtt.clearValue.depthStencil.stencil = cmd.passDepth.clear.stencil;
                            if (cmd.passDepth.resolveView.IsValid()) {
                                if (auto* rtv = device_->textureViews_.Get(
                                        cmd.passDepth.resolveView, device_->GetId())) {
                                    queueImageTransition(rtv->texture, rtv->baseMip, 1,
                                                         rtv->baseArrayLayer, rtv->arrayLayerCount,
                                                         rtv->aspect, ResourceState::DepthReadWrite,
                                                         true);
                                    depthAtt.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
                                    depthAtt.resolveImageView = rtv->view;
                                    depthAtt.resolveImageLayout =
                                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                                }
                            }
                            hasDepth = true;
                        }
                    }

                    flushBatchedBarriers();

                    currentPassExtent = ext;
                    Rect area = cmd.passArea;
                    if (area.width == 0 && area.height == 0) {
                        area = {0, 0, ext.width, ext.height};
                    }
                    VkRenderingInfo ri{};
                    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
                    ri.renderArea = {{area.x, area.y}, {area.width, area.height}};
                    ri.layerCount = 1;
                    ri.colorAttachmentCount = static_cast<uint32_t>(colorAtts.size());
                    ri.pColorAttachments = colorAtts.empty() ? nullptr : colorAtts.data();
                    if (hasDepth) {
                        ri.pDepthAttachment = &depthAtt;
                        if (hasStencil) ri.pStencilAttachment = &depthAtt;
                    }
                    dp.vkCmdBeginRendering(cb, &ri);
                    insideRendering = true;

                    VkViewport vp{static_cast<float>(area.x),
                                  static_cast<float>(area.y + area.height),
                                  static_cast<float>(area.width),
                                  -static_cast<float>(area.height), 0.0f, 1.0f};
                    dp.vkCmdSetViewport(cb, 0, 1, &vp);
                    VkRect2D sc{{area.x, area.y}, {area.width, area.height}};
                    dp.vkCmdSetScissor(cb, 0, 1, &sc);
                    break;
                }
                case VkIrCommand::Type::EndRenderPass: {
                    dp.vkCmdEndRendering(cb);
                    insideRendering = false;
                    break;
                }
                case VkIrCommand::Type::Draw: {
                    dp.vkCmdDraw(cb, cmd.u32A, cmd.u32B, cmd.u32C, cmd.u32D);
                    ++drawCount;
                    break;
                }
                case VkIrCommand::Type::DrawIndexed: {
                    dp.vkCmdDrawIndexed(cb, cmd.u32A, cmd.u32B, cmd.u32C, cmd.i32A, cmd.u32D);
                    ++drawCount;
                    break;
                }
                case VkIrCommand::Type::DrawIndirect: {
                    if (!insideRendering) {
                        emitBufferTransition(cmd.bufA, ResourceState::IndirectArgument, false);
                    }
                    if (auto* b = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                        dp.vkCmdDrawIndirect(cb, b->buffer, cmd.offsetA, cmd.u32A, cmd.u32B);
                        ++drawCount;
                    }
                    break;
                }
                case VkIrCommand::Type::DrawIndexedIndirect: {
                    if (!insideRendering) {
                        emitBufferTransition(cmd.bufA, ResourceState::IndirectArgument, false);
                    }
                    if (auto* b = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                        dp.vkCmdDrawIndexedIndirect(cb, b->buffer, cmd.offsetA, cmd.u32A, cmd.u32B);
                        ++drawCount;
                    }
                    break;
                }
                case VkIrCommand::Type::DrawIndexedIndirectCount: {
                    if (!insideRendering) {
                        emitBufferTransition(cmd.bufA, ResourceState::IndirectArgument, false);
                        emitBufferTransition(cmd.bufB, ResourceState::IndirectArgument, false);
                    }
                    auto* bArgs = device_->buffers_.Get(cmd.bufA, device_->GetId());
                    auto* bCnt = device_->buffers_.Get(cmd.bufB, device_->GetId());
                    if (bArgs && bCnt && dp.vkCmdDrawIndexedIndirectCount) {
                        dp.vkCmdDrawIndexedIndirectCount(cb, bArgs->buffer, cmd.offsetA,
                                                         bCnt->buffer, cmd.offsetB, cmd.u32A,
                                                         cmd.u32B);
                        ++drawCount;
                    }
                    break;
                }
                case VkIrCommand::Type::Dispatch: {
                    flushBatchedBarriers();
                    dp.vkCmdDispatch(cb, cmd.u32A, cmd.u32B, cmd.u32C);
                    ++dispatchCount;
                    break;
                }
                case VkIrCommand::Type::DispatchIndirect: {
                    emitBufferTransition(cmd.bufA, ResourceState::IndirectArgument, false);
                    if (auto* b = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                        dp.vkCmdDispatchIndirect(cb, b->buffer, cmd.offsetA);
                        ++dispatchCount;
                    }
                    break;
                }
                case VkIrCommand::Type::DispatchMesh: {
                    if (dp.vkCmdDrawMeshTasksEXT) {
                        dp.vkCmdDrawMeshTasksEXT(cb, cmd.u32A, cmd.u32B, cmd.u32C);
                        ++drawCount;
                    }
                    break;
                }
                case VkIrCommand::Type::DispatchMeshIndirect: {
                    if (!insideRendering) {
                        emitBufferTransition(cmd.bufA, ResourceState::IndirectArgument, false);
                    }
                    if (dp.vkCmdDrawMeshTasksIndirectEXT) {
                        if (auto* b = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                            dp.vkCmdDrawMeshTasksIndirectEXT(cb, b->buffer, cmd.offsetA, 1, 12);
                            ++drawCount;
                        }
                    }
                    break;
                }
                case VkIrCommand::Type::BuildAccelerationStructure: {
                    auto* dst = device_->accelStructs_.Get(cmd.asDst, device_->GetId());
                    if (!dst || !dp.vkCmdBuildAccelerationStructuresKHR) break;

                    if (dst->type == AccelerationStructureType::TopLevel) {
                        emitGlobalAsBarrierIfPending();
                    }

                    const bool isUpdate =
                        (cmd.asBuildMode == AccelerationStructureBuildMode::Update);
                    const auto& geomsToUse =
                        (!cmd.asGeometries.empty() ||
                         dst->type == AccelerationStructureType::TopLevel)
                            ? cmd.asGeometries
                            : dst->lastGeometries;
                    Handle<Buffer> instBufH =
                        cmd.bufA.IsValid() ? cmd.bufA : dst->lastInstanceBuffer;
                    uint64_t instOff =
                        cmd.bufA.IsValid() ? cmd.offsetA : dst->lastInstanceOffset;
                    uint32_t instCnt =
                        cmd.u32A > 0 ? cmd.u32A : dst->builtInstanceCount;

                    if (isAuto) {
                        VkMemoryBarrier2 inMb{};
                        inMb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                        inMb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                        inMb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
                        inMb.dstStageMask =
                            filterStages(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
                        inMb.dstAccessMask =
                            filterAccess(VK_ACCESS_2_SHADER_READ_BIT |
                                         VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                         VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
                        pendingMemBarriers.push_back(inMb);
                        flushBatchedBarriers();
                    }

                    uint64_t scratchSize =
                        isUpdate ? std::max<uint64_t>(dst->updateScratchBytes, dst->buildScratchBytes)
                                 : dst->buildScratchBytes;
                    Handle<Buffer> scratchH{};
                    if (!device_->AllocateInternalDeviceBuffer(
                             std::max<uint64_t>(scratchSize, 256ull),
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, false, scratchH)
                             .ok()) {
                        break;
                    }
                    cl->AddFlushedStagingBuffer(scratchH);
                    auto* scratchObj = device_->buffers_.Get(scratchH, device_->GetId());

                    std::vector<VkAccelerationStructureGeometryKHR> vkGeoms;
                    std::vector<VkAccelerationStructureBuildRangeInfoKHR> vkRanges;
                    if (dst->type == AccelerationStructureType::TopLevel) {
                        auto* ib = device_->buffers_.Get(instBufH, device_->GetId());
                        if (!ib) break;
                        VkAccelerationStructureGeometryKHR g{};
                        g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
                        g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
                        g.geometry.instances.sType =
                            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
                        g.geometry.instances.arrayOfPointers = VK_FALSE;
                        g.geometry.instances.data.deviceAddress =
                            ib->internalDeviceAddress + instOff;
                        vkGeoms.push_back(g);
                        vkRanges.push_back({instCnt, 0, 0, 0});
                    } else {
                        for (const auto& gd : geomsToUse) {
                            VkAccelerationStructureGeometryKHR g{};
                            g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
                            if (gd.kind == GeometryDesc::Kind::Triangles) {
                                const auto& t = gd.triangles;
                                auto* vb = device_->buffers_.Get(t.vertexBuffer, device_->GetId());
                                if (!vb) continue;
                                g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                                g.flags = t.opaque ? static_cast<VkFlags>(VK_GEOMETRY_OPAQUE_BIT_KHR) : 0u;
                                g.geometry.triangles.sType =
                                    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
                                g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
                                g.geometry.triangles.vertexData.deviceAddress =
                                    vb->internalDeviceAddress + t.vertexOffset;
                                g.geometry.triangles.vertexStride = t.vertexStride;
                                g.geometry.triangles.maxVertex = t.vertexCount - 1;
                                uint32_t primCnt = 0;
                                if (t.indexCount > 0) {
                                    auto* ib =
                                        device_->buffers_.Get(t.indexBuffer, device_->GetId());
                                    if (!ib) continue;
                                    g.geometry.triangles.indexType =
                                        (t.indexFormat == IndexFormat::UInt16)
                                            ? VK_INDEX_TYPE_UINT16
                                            : VK_INDEX_TYPE_UINT32;
                                    g.geometry.triangles.indexData.deviceAddress =
                                        ib->internalDeviceAddress + t.indexOffset;
                                    primCnt = t.indexCount / 3;
                                } else {
                                    g.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
                                    primCnt = t.vertexCount / 3;
                                }
                                vkGeoms.push_back(g);
                                vkRanges.push_back({primCnt, 0, 0, 0});
                            } else {
                                const auto& a = gd.aabbs;
                                auto* ab = device_->buffers_.Get(a.buffer, device_->GetId());
                                if (!ab) continue;
                                g.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
                                g.geometry.aabbs.sType =
                                    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
                                g.geometry.aabbs.data.deviceAddress =
                                    ab->internalDeviceAddress + a.offset;
                                g.geometry.aabbs.stride = a.stride;
                                vkGeoms.push_back(g);
                                vkRanges.push_back({a.count, 0, 0, 0});
                            }
                        }
                    }

                    VkAccelerationStructureBuildGeometryInfoKHR bgi{};
                    bgi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
                    bgi.type = (dst->type == AccelerationStructureType::TopLevel)
                                   ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
                                   : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
                    bgi.flags = BuildVkAsBuildFlagsCmd(dst->allowUpdate, dst->allowCompaction,
                                                       cmd.asBuildFlags);
                    bgi.mode = isUpdate ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                                        : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
                    bgi.srcAccelerationStructure = isUpdate ? dst->accel : VK_NULL_HANDLE;
                    bgi.dstAccelerationStructure = dst->accel;
                    bgi.geometryCount = static_cast<uint32_t>(vkGeoms.size());
                    bgi.pGeometries = vkGeoms.data();
                    bgi.scratchData.deviceAddress = scratchObj->internalDeviceAddress;

                    const VkAccelerationStructureBuildRangeInfoKHR* pRange = vkRanges.data();
                    dp.vkCmdBuildAccelerationStructuresKHR(cb, 1, &bgi, &pRange);

                    stagedStates[{2, cmd.asDst.index, 0, 0, queueId_}] = {
                        ResourceState::AccelerationStructureWrite, true};
                    stagedPendingBlas.insert(cmd.asDst.index);

                    if (dst->allowCompaction && dst->compactQueryPool &&
                        dp.vkCmdWriteAccelerationStructuresPropertiesKHR) {
                        dst->cachedCompactedSize.store(0, std::memory_order_release);
                        VkMemoryBarrier2 qmb{};
                        qmb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                        qmb.srcStageMask =
                            filterStages(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
                        qmb.srcAccessMask =
                            filterAccess(VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
                        qmb.dstStageMask =
                            filterStages(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
                        qmb.dstAccessMask =
                            filterAccess(VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
                        VkDependencyInfo qdi{};
                        qdi.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                        qdi.memoryBarrierCount = 1;
                        qdi.pMemoryBarriers = &qmb;
                        dp.vkCmdPipelineBarrier2(cb, &qdi);
                        dp.vkCmdResetQueryPool(cb, dst->compactQueryPool, 0, 1);
                        dp.vkCmdWriteAccelerationStructuresPropertiesKHR(
                            cb, 1, &dst->accel,
                            VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
                            dst->compactQueryPool, 0);
                    }
                    break;
                }
                case VkIrCommand::Type::CopyAccelerationStructure: {
                    auto* dst = device_->accelStructs_.Get(cmd.asDst, device_->GetId());
                    auto* src = device_->accelStructs_.Get(cmd.asSrc, device_->GetId());
                    if (!dst || !src || !dp.vkCmdCopyAccelerationStructureKHR) break;
                    if (isAuto) {
                        VkMemoryBarrier2 mb{};
                        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                        mb.srcStageMask =
                            filterStages(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
                        mb.srcAccessMask =
                            filterAccess(VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
                        mb.dstStageMask =
                            filterStages(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
                        mb.dstAccessMask =
                            filterAccess(VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                         VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
                        pendingMemBarriers.push_back(mb);
                        flushBatchedBarriers();
                    }
                    VkCopyAccelerationStructureInfoKHR ci{};
                    ci.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
                    ci.src = src->accel;
                    ci.dst = dst->accel;
                    ci.mode = (cmd.asCopyMode == AccelerationStructureCopyMode::Compact)
                                  ? VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR
                                  : VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR;
                    dp.vkCmdCopyAccelerationStructureKHR(cb, &ci);
                    stagedStates[{2, cmd.asDst.index, 0, 0, queueId_}] = {
                        ResourceState::AccelerationStructureWrite, true};
                    stagedPendingBlas.insert(cmd.asDst.index);
                    break;
                }
                case VkIrCommand::Type::DispatchRays: {
                    emitGlobalAsBarrierIfPending();
                    flushBatchedBarriers();
                    auto* sbt = device_->sbts_.Get(cmd.sbt, device_->GetId());
                    if (sbt && dp.vkCmdTraceRaysKHR) {
                        sbt->everSubmitted = true;
                        uint32_t rgenIdx = static_cast<uint32_t>(cmd.offsetA & 0xFFFFFFFFu);
                        uint32_t missIdx = static_cast<uint32_t>(cmd.offsetA >> 32u);
                        uint32_t hitIdx = static_cast<uint32_t>(cmd.offsetB & 0xFFFFFFFFu);
                        uint32_t callIdx = static_cast<uint32_t>(cmd.offsetB >> 32u);
                        auto rgen = sbt->GetVkRegion(SbtRegion::RayGen, rgenIdx, true);
                        auto miss = sbt->GetVkRegion(SbtRegion::Miss, missIdx, false);
                        auto hit = sbt->GetVkRegion(SbtRegion::Hit, hitIdx, false);
                        auto call = sbt->GetVkRegion(SbtRegion::Callable, callIdx, false);
                        dp.vkCmdTraceRaysKHR(cb, &rgen, &miss, &hit, &call, cmd.u32A, cmd.u32B,
                                             cmd.u32C);
                        ++dispatchCount;
                    }
                    break;
                }
                case VkIrCommand::Type::DispatchRaysIndirect: {
                    emitGlobalAsBarrierIfPending();
                    emitBufferTransition(cmd.bufA, ResourceState::IndirectArgument, false);
                    auto* sbt = device_->sbts_.Get(cmd.sbt, device_->GetId());
                    auto* args = device_->buffers_.Get(cmd.bufA, device_->GetId());
                    if (sbt && args && dp.vkCmdTraceRaysIndirectKHR) {
                        sbt->everSubmitted = true;
                        auto rgen = sbt->GetVkRegion(SbtRegion::RayGen, cmd.u32A, true);
                        auto miss = sbt->GetVkRegion(SbtRegion::Miss, cmd.u32B, false);
                        auto hit = sbt->GetVkRegion(SbtRegion::Hit, cmd.u32C, false);
                        auto call = sbt->GetVkRegion(SbtRegion::Callable, cmd.u32D, false);
                        dp.vkCmdTraceRaysIndirectKHR(
                            cb, &rgen, &miss, &hit, &call,
                            args->internalDeviceAddress + cmd.offsetA);
                        ++dispatchCount;
                    }
                    break;
                }
                case VkIrCommand::Type::CopyBuffer: {
                    emitBufferTransition(cmd.bufB, ResourceState::CopySrc, false);
                    emitBufferTransition(cmd.bufA, ResourceState::CopyDst, true);
                    auto* dst = device_->buffers_.Get(cmd.bufA, device_->GetId());
                    auto* src = device_->buffers_.Get(cmd.bufB, device_->GetId());
                    if (dst && src) {
                        VkBufferCopy region{cmd.offsetB, cmd.offsetA, cmd.size};
                        dp.vkCmdCopyBuffer(cb, src->buffer, dst->buffer, 1, &region);
                    }
                    break;
                }
                case VkIrCommand::Type::CopyTexture: {
                    const auto& c = cmd.copyTex;
                    emitImageTransition(c.src, c.srcRange.baseMip, 1, c.srcRange.baseArrayLayer, 1,
                                        c.aspect, ResourceState::CopySrc, false);
                    emitImageTransition(c.dst, c.dstRange.baseMip, 1, c.dstRange.baseArrayLayer, 1,
                                        c.aspect, ResourceState::CopyDst, true);
                    auto* src = device_->textures_.Get(c.src, device_->GetId());
                    auto* dst = device_->textures_.Get(c.dst, device_->GetId());
                    if (src && dst) {
                        VkFlags asp = ToVkImageAspect(src->info.format, c.aspect);
                        VkImageCopy ic{};
                        ic.srcSubresource = {asp, c.srcRange.baseMip, c.srcRange.baseArrayLayer, 1};
                        ic.srcOffset = {c.srcOffset.x, c.srcOffset.y, c.srcOffset.z};
                        ic.dstSubresource = {asp, c.dstRange.baseMip, c.dstRange.baseArrayLayer, 1};
                        ic.dstOffset = {c.dstOffset.x, c.dstOffset.y, c.dstOffset.z};
                        ic.extent = {c.extent.width, c.extent.height, c.extent.depth};
                        dp.vkCmdCopyImage(cb, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                          dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
                    }
                    break;
                }
                case VkIrCommand::Type::CopyBufferToTexture: {
                    const auto& c = cmd.copyBufTex;
                    emitBufferTransition(c.buffer, ResourceState::CopySrc, false);
                    emitImageTransition(c.texture, c.range.baseMip, 1, c.range.baseArrayLayer, 1,
                                        c.aspect, ResourceState::CopyDst, true);
                    auto* buf = device_->buffers_.Get(c.buffer, device_->GetId());
                    auto* tex = device_->textures_.Get(c.texture, device_->GetId());
                    if (buf && tex) {
                        FormatInfo fi = GetStaticFormatInfo(tex->info.format, c.aspect);
                        uint32_t rowTexels = 0;
                        if (c.rowPitch > 0 && fi.bytesPerBlock > 0) {
                            rowTexels = static_cast<uint32_t>((c.rowPitch / fi.bytesPerBlock) *
                                                              fi.blockExtent.width);
                        }
                        VkBufferImageCopy bic{};
                        bic.bufferOffset = c.bufferOffset;
                        bic.bufferRowLength = rowTexels;
                        bic.imageSubresource = {ToVkImageAspect(tex->info.format, c.aspect),
                                                c.range.baseMip, c.range.baseArrayLayer, 1};
                        bic.imageOffset = {c.textureOffset.x, c.textureOffset.y, c.textureOffset.z};
                        bic.imageExtent = {c.extent.width, c.extent.height, c.extent.depth};
                        dp.vkCmdCopyBufferToImage(cb, buf->buffer, tex->image,
                                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
                    }
                    break;
                }
                case VkIrCommand::Type::CopyTextureToBuffer: {
                    const auto& c = cmd.copyBufTex;
                    emitImageTransition(c.texture, c.range.baseMip, 1, c.range.baseArrayLayer, 1,
                                        c.aspect, ResourceState::CopySrc, false);
                    emitBufferTransition(c.buffer, ResourceState::CopyDst, true);
                    auto* buf = device_->buffers_.Get(c.buffer, device_->GetId());
                    auto* tex = device_->textures_.Get(c.texture, device_->GetId());
                    if (buf && tex) {
                        FormatInfo fi = GetStaticFormatInfo(tex->info.format, c.aspect);
                        uint32_t rowTexels = 0;
                        if (c.rowPitch > 0 && fi.bytesPerBlock > 0) {
                            rowTexels = static_cast<uint32_t>((c.rowPitch / fi.bytesPerBlock) *
                                                              fi.blockExtent.width);
                        }
                        VkBufferImageCopy bic{};
                        bic.bufferOffset = c.bufferOffset;
                        bic.bufferRowLength = rowTexels;
                        bic.imageSubresource = {ToVkImageAspect(tex->info.format, c.aspect),
                                                c.range.baseMip, c.range.baseArrayLayer, 1};
                        bic.imageOffset = {c.textureOffset.x, c.textureOffset.y, c.textureOffset.z};
                        bic.imageExtent = {c.extent.width, c.extent.height, c.extent.depth};
                        dp.vkCmdCopyImageToBuffer(cb, tex->image,
                                                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf->buffer,
                                                  1, &bic);
                    }
                    break;
                }
                case VkIrCommand::Type::ResolveTexture: {
                    const auto& c = cmd.resolveTex;
                    emitImageTransition(c.src, c.srcRange.baseMip, 1, c.srcRange.baseArrayLayer, 1,
                                        c.aspect, ResourceState::ResolveSrc, false);
                    emitImageTransition(c.dst, c.dstRange.baseMip, 1, c.dstRange.baseArrayLayer, 1,
                                        c.aspect, ResourceState::ResolveDst, true);
                    auto* src = device_->textures_.Get(c.src, device_->GetId());
                    auto* dst = device_->textures_.Get(c.dst, device_->GetId());
                    if (src && dst) {
                        VkFlags asp = ToVkImageAspect(src->info.format, c.aspect);
                        VkImageResolve ir{};
                        ir.srcSubresource = {asp, c.srcRange.baseMip, c.srcRange.baseArrayLayer, 1};
                        ir.srcOffset = {c.srcOffset.x, c.srcOffset.y, c.srcOffset.z};
                        ir.dstSubresource = {asp, c.dstRange.baseMip, c.dstRange.baseArrayLayer, 1};
                        ir.dstOffset = {c.dstOffset.x, c.dstOffset.y, c.dstOffset.z};
                        ir.extent = {c.extent.width, c.extent.height, c.extent.depth};
                        dp.vkCmdResolveImage(cb, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                             dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                             &ir);
                    }
                    break;
                }
                case VkIrCommand::Type::ClearRenderTarget: {
                    if (auto* tv = device_->textureViews_.Get(cmd.viewA, device_->GetId())) {
                        auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
                        if (tex) {
                            emitImageTransition(tv->texture, tv->baseMip, 1, tv->baseArrayLayer,
                                                tv->arrayLayerCount, tv->aspect,
                                                ResourceState::RenderTarget, true);
                            VkRenderingAttachmentInfo rai{};
                            rai.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                            rai.imageView = tv->view;
                            rai.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            rai.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                            rai.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                            rai.clearValue.color.float32[0] = cmd.clearValue.color.r;
                            rai.clearValue.color.float32[1] = cmd.clearValue.color.g;
                            rai.clearValue.color.float32[2] = cmd.clearValue.color.b;
                            rai.clearValue.color.float32[3] = cmd.clearValue.color.a;
                            VkRenderingInfo ri{};
                            ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
                            ri.renderArea = {
                                {0, 0},
                                {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                                 std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)}};
                            ri.layerCount = tv->arrayLayerCount;
                            ri.colorAttachmentCount = 1;
                            ri.pColorAttachments = &rai;
                            dp.vkCmdBeginRendering(cb, &ri);
                            dp.vkCmdEndRendering(cb);
                        }
                    }
                    break;
                }
                case VkIrCommand::Type::ClearDepthStencil: {
                    if (auto* tv = device_->textureViews_.Get(cmd.viewA, device_->GetId())) {
                        auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
                        if (tex) {
                            FormatInfo dfi = GetStaticFormatInfo(tv->format, TextureAspect::All);
                            emitImageTransition(tv->texture, tv->baseMip, 1, tv->baseArrayLayer,
                                                tv->arrayLayerCount, tv->aspect,
                                                ResourceState::DepthWrite, true);
                            VkRenderingAttachmentInfo dai{};
                            dai.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                            dai.imageView = tv->view;
                            dai.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                            dai.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                            dai.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                            dai.clearValue.depthStencil.depth = cmd.clearDepth;
                            dai.clearValue.depthStencil.stencil = cmd.clearStencil;
                            VkRenderingInfo ri{};
                            ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
                            ri.renderArea = {
                                {0, 0},
                                {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                                 std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)}};
                            ri.layerCount = tv->arrayLayerCount;
                            ri.pDepthAttachment = &dai;
                            if (dfi.stencil) ri.pStencilAttachment = &dai;
                            dp.vkCmdBeginRendering(cb, &ri);
                            dp.vkCmdEndRendering(cb);
                        }
                    }
                    break;
                }
                case VkIrCommand::Type::ClearBuffer: {
                    emitBufferTransition(cmd.bufA, ResourceState::CopyDst, true);
                    if (auto* b = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                        dp.vkCmdFillBuffer(cb, b->buffer, cmd.offsetA, cmd.size, cmd.u32A);
                    }
                    break;
                }
                case VkIrCommand::Type::ResetQueryPool: {
                    if (auto* qp = device_->queryPools_.Get(cmd.queryPool, device_->GetId())) {
                        dp.vkCmdResetQueryPool(cb, qp->pool, cmd.u32A, cmd.u32B);
                    }
                    break;
                }
                case VkIrCommand::Type::BeginQuery: {
                    if (auto* qp = device_->queryPools_.Get(cmd.queryPool, device_->GetId())) {
                        dp.vkCmdBeginQuery(cb, qp->pool, cmd.u32A, 0);
                    }
                    break;
                }
                case VkIrCommand::Type::EndQuery: {
                    if (auto* qp = device_->queryPools_.Get(cmd.queryPool, device_->GetId())) {
                        dp.vkCmdEndQuery(cb, qp->pool, cmd.u32A);
                        qp->lastWriteQueue = this;
                        qp->lastWriteValue = nextVal;
                    }
                    break;
                }
                case VkIrCommand::Type::WriteTimestamp: {
                    if (auto* qp = device_->queryPools_.Get(cmd.queryPool, device_->GetId())) {
                        dp.vkCmdWriteTimestamp(cb, ToVkTimestampStage(cmd.tsPoint), qp->pool,
                                               cmd.u32A);
                        qp->lastWriteQueue = this;
                        qp->lastWriteValue = nextVal;
                    }
                    break;
                }
                case VkIrCommand::Type::PrepareForPresent: {
                    if (auto* sc = device_->swapChains_.Get(cmd.swapChain, device_->GetId())) {
                        Handle<Texture> img = sc->GetImage(cmd.u32A);
                        emitImageTransition(img, 0, 1, 0, 1, TextureAspect::All,
                                            ResourceState::Present, false);
                        presentRenderFinishedSem =
                            device_->FindSwapChainRenderFinishedSemaphore(cmd.swapChain, cmd.u32A);
                    }
                    break;
                }
                case VkIrCommand::Type::ResourceBarrier: {
                    std::vector<VkMemoryBarrier2> manualMemBarriers;
                    std::vector<VkBufferMemoryBarrier2> manualBufBarriers;
                    std::vector<VkImageMemoryBarrier2> manualImgBarriers;
                    size_t endIdx = cmdIdx;
                    while (endIdx < cmds.size() &&
                           cmds[endIdx].type == VkIrCommand::Type::ResourceBarrier) {
                        const auto& bd = cmds[endIdx].barrier;
                        auto srcM = ToVkStateMapping(bd.before);
                        auto dstM = ToVkStateMapping(bd.after);
                        bool afterIsWrite =
                            (bd.after == ResourceState::StorageWrite ||
                             bd.after == ResourceState::StorageReadWrite ||
                             bd.after == ResourceState::CopyDst ||
                             bd.after == ResourceState::RenderTarget ||
                             bd.after == ResourceState::DepthWrite ||
                             bd.after == ResourceState::DepthReadWrite ||
                             bd.after == ResourceState::AccelerationStructureWrite);
                        if (bd.buffer.IsValid()) {
                            if (auto* b = device_->buffers_.Get(bd.buffer, device_->GetId())) {
                                const bool needAliasBarrier =
                                    (bd.before == ResourceState::Undefined && b->isAliasedReuse);
                                if (needAliasBarrier) {
                                    VkMemoryBarrier2 amb{};
                                    amb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                                    amb.srcStageMask =
                                        filterStages(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
                                    amb.srcAccessMask = filterAccess(VK_ACCESS_2_MEMORY_WRITE_BIT);
                                    amb.dstStageMask = filterStages(dstM.stageMask);
                                    amb.dstAccessMask = filterAccess(
                                        dstM.accessMask | VK_ACCESS_2_MEMORY_READ_BIT |
                                        VK_ACCESS_2_MEMORY_WRITE_BIT);
                                    manualMemBarriers.push_back(amb);
                                }
                                VkBufferMemoryBarrier2 bmb{};
                                bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
                                bmb.srcStageMask = filterStages(
                                    needAliasBarrier ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                                                     : srcM.stageMask);
                                bmb.srcAccessMask = filterAccess(
                                    needAliasBarrier ? VK_ACCESS_2_MEMORY_WRITE_BIT
                                                     : srcM.accessMask);
                                bmb.dstStageMask = filterStages(dstM.stageMask);
                                bmb.dstAccessMask = filterAccess(dstM.accessMask);
                                bmb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                                bmb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                                bmb.buffer = b->buffer;
                                bmb.offset = 0;
                                bmb.size = VK_WHOLE_SIZE;
                                manualBufBarriers.push_back(bmb);
                                stagedStates[{0, bd.buffer.index, 0, 0, queueId_}] = {
                                    bd.after, afterIsWrite};
                            }
                        } else if (bd.texture.IsValid()) {
                            if (auto* t = device_->textures_.Get(bd.texture, device_->GetId())) {
                                uint32_t mCnt = (bd.range.mipCount == 0)
                                                    ? (t->info.mipLevels - bd.range.baseMip)
                                                    : bd.range.mipCount;
                                uint32_t lCnt =
                                    (bd.range.arrayLayerCount == 0)
                                        ? (t->info.arrayLayers - bd.range.baseArrayLayer)
                                        : bd.range.arrayLayerCount;
                                const bool needAliasBarrier =
                                    (bd.before == ResourceState::Undefined && t->isAliasedReuse);
                                if (needAliasBarrier) {
                                    VkMemoryBarrier2 amb{};
                                    amb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                                    amb.srcStageMask =
                                        filterStages(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
                                    amb.srcAccessMask = filterAccess(VK_ACCESS_2_MEMORY_WRITE_BIT);
                                    amb.dstStageMask = filterStages(dstM.stageMask);
                                    amb.dstAccessMask = filterAccess(
                                        dstM.accessMask | VK_ACCESS_2_MEMORY_READ_BIT |
                                        VK_ACCESS_2_MEMORY_WRITE_BIT);
                                    manualMemBarriers.push_back(amb);
                                }
                                VkImageMemoryBarrier2 imb{};
                                imb.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                                imb.srcStageMask = filterStages(
                                    needAliasBarrier ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                                                     : srcM.stageMask);
                                imb.srcAccessMask = filterAccess(
                                    needAliasBarrier ? VK_ACCESS_2_MEMORY_WRITE_BIT
                                                     : srcM.accessMask);
                                imb.dstStageMask = filterStages(dstM.stageMask);
                                imb.dstAccessMask = filterAccess(dstM.accessMask);
                                imb.oldLayout = srcM.layout;
                                imb.newLayout = dstM.layout;
                                imb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                                imb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                                imb.image = t->image;
                                imb.subresourceRange = {
                                    ToVkImageAspect(t->info.format, TextureAspect::All),
                                    bd.range.baseMip, mCnt, bd.range.baseArrayLayer, lCnt};
                                manualImgBarriers.push_back(imb);
                                stagedStates[{1, bd.texture.index, bd.range.baseMip,
                                              bd.range.baseArrayLayer, queueId_}] = {
                                    bd.after, afterIsWrite};
                            }
                        } else if (bd.accelerationStructure.IsValid()) {
                            VkMemoryBarrier2 mb{};
                            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                            mb.srcStageMask = filterStages(srcM.stageMask);
                            mb.srcAccessMask = filterAccess(srcM.accessMask);
                            mb.dstStageMask = filterStages(dstM.stageMask);
                            mb.dstAccessMask = filterAccess(dstM.accessMask);
                            manualMemBarriers.push_back(mb);
                            stagedStates[{2, bd.accelerationStructure.index, 0, 0, queueId_}] = {
                                bd.after, afterIsWrite};
                            if (!afterIsWrite) {
                                stagedPendingBlas.erase(bd.accelerationStructure.index);
                            }
                        }
                        ++endIdx;
                    }
                    if (!manualMemBarriers.empty() || !manualBufBarriers.empty() ||
                        !manualImgBarriers.empty()) {
                        VkDependencyInfo di{};
                        di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                        di.memoryBarrierCount = static_cast<uint32_t>(manualMemBarriers.size());
                        di.pMemoryBarriers =
                            manualMemBarriers.empty() ? nullptr : manualMemBarriers.data();
                        di.bufferMemoryBarrierCount =
                            static_cast<uint32_t>(manualBufBarriers.size());
                        di.pBufferMemoryBarriers =
                            manualBufBarriers.empty() ? nullptr : manualBufBarriers.data();
                        di.imageMemoryBarrierCount =
                            static_cast<uint32_t>(manualImgBarriers.size());
                        di.pImageMemoryBarriers =
                            manualImgBarriers.empty() ? nullptr : manualImgBarriers.data();
                        dp.vkCmdPipelineBarrier2(cb, &di);
                        barrierCount += manualMemBarriers.size() + manualBufBarriers.size() +
                                        manualImgBarriers.size();
                    }
                    cmdIdx = endIdx - 1;
                    break;
                }
                case VkIrCommand::Type::BeginDebugLabel: {
                    if (dp.vkCmdBeginDebugUtilsLabelEXT) {
                        VkDebugUtilsLabelEXT lbl{};
                        lbl.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
                        lbl.pLabelName = cmd.debugLabel.c_str();
                        lbl.color[0] = 0.2f;
                        lbl.color[1] = 0.6f;
                        lbl.color[2] = 1.0f;
                        lbl.color[3] = 1.0f;
                        dp.vkCmdBeginDebugUtilsLabelEXT(cb, &lbl);
                    }
                    break;
                }
                case VkIrCommand::Type::EndDebugLabel: {
                    if (dp.vkCmdEndDebugUtilsLabelEXT) {
                        dp.vkCmdEndDebugUtilsLabelEXT(cb);
                    }
                    break;
                }
            }
        }

        vr = dp.vkEndCommandBuffer(cb);
        if (vr != VK_SUCCESS) {
            rollbackAs();
            return VkResultToRhi(vr, "vkEndCommandBuffer");
        }

        VkCommandBufferSubmitInfo cbsi{};
        cbsi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        cbsi.commandBuffer = cb;
        cmdInfos.push_back(cbsi);
    }

    // 5. 提交到真实 VkQueue（vkQueueSubmit2 + 信号 Timeline Semaphore）
    FenceValue signaledVal = fence_.AdvanceSignaled();
    std::vector<VkSemaphoreSubmitInfo> sigSems;
    VkSemaphoreSubmitInfo sigInfo{};
    sigInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    sigInfo.semaphore = fence_.GetVkSemaphore();
    sigInfo.value = signaledVal;
    sigInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    sigSems.push_back(sigInfo);

    if (presentRenderFinishedSem) {
        VkSemaphoreSubmitInfo binSig{};
        binSig.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        binSig.semaphore = presentRenderFinishedSem;
        binSig.value = 0;
        binSig.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        sigSems.push_back(binSig);
    }

    VkSubmitInfo2 si2{};
    si2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si2.waitSemaphoreInfoCount = static_cast<uint32_t>(waitSems.size());
    si2.pWaitSemaphoreInfos = waitSems.data();
    si2.commandBufferInfoCount = static_cast<uint32_t>(cmdInfos.size());
    si2.pCommandBufferInfos = cmdInfos.data();
    si2.signalSemaphoreInfoCount = static_cast<uint32_t>(sigSems.size());
    si2.pSignalSemaphoreInfos = sigSems.data();

    VkResult vr = dp.vkQueueSubmit2(queue_, 1, &si2, VK_NULL_HANDLE);
    if (vr != VK_SUCCESS) {
        rollbackAs();
        if (vr == VK_ERROR_DEVICE_LOST) {
            device_->SetFatalError(ErrorCode::DeviceLost, "vkQueueSubmit2 returned DEVICE_LOST");
        }
        return VkResultToRhi(vr, "vkQueueSubmit2");
    }

    device_->globalStates_ = std::move(stagedStates);
    device_->transientInitializedSubresources_ = std::move(stagedTransientInit);
    device_->pendingBlasWritesPerQueue_[queueId_ % kMaxQueues] = std::move(stagedPendingBlas);

    SubmissionToken tok{device_->GetId(), queueId_, signaledVal};
    for (VulkanCommandList* cl : lists) {
        for (const auto& bh : cl->GetReferencedBindlessHeaps()) {
            if (auto* heap = device_->bindlessHeaps_.Get(bh, device_->GetId())) {
                heap->RecordInFlightUse(tok);
            }
        }
        cl->MarkSubmitted(this, signaledVal);
        cl->RetireFlushedStagingBuffers();
        for (VulkanCommandList* sec : cl->GetReferencedSecondaries()) {
            if (sec) sec->MarkSubmitted(this, signaledVal);
        }
    }
    if (device_->statsEnabled_) {
        device_->statBarriers_.fetch_add(barrierCount, std::memory_order_relaxed);
        device_->statDrawCalls_.fetch_add(drawCount, std::memory_order_relaxed);
        device_->statDispatchCalls_.fetch_add(dispatchCount, std::memory_order_relaxed);
    }
    if (presentRenderFinishedSem) {
        device_->BindTokenToPresentSemaphore(tok, presentRenderFinishedSem);
    }
    if (out) *out = tok;
    return Result::Success();
}

// ============================================================================
// VulkanCommandList
// ============================================================================
VulkanCommandList::VulkanCommandList(VulkanDevice* device, const CommandListDesc& desc,
                                     bool autoBarriers, uint32_t familyIndex)
    : device_(device),
      queueType_(desc.queueType),
      level_(desc.level),
      autoBarriers_(autoBarriers) {
    if (level_ == CommandListLevel::Primary) {
        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = familyIndex;
        (void)device_->Dp().vkCreateCommandPool(device_->GetVkDevice(), &cpci, nullptr, &cmdPool_);

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmdPool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        (void)device_->Dp().vkAllocateCommandBuffers(device_->GetVkDevice(), &cbai, &cmdBuf_);
    } else if (desc.inheritance) {
        inheritedColorFormats_.assign(desc.inheritance->colorFormats.begin(),
                                      desc.inheritance->colorFormats.end());
        inheritedDepthFormat_ = desc.inheritance->depthStencilFormat;
        inheritedSampleCount_ = desc.inheritance->sampleCount;
        inheritedDepthReadOnly_ = desc.inheritance->depthReadOnly;
        inheritedRenderArea_ = desc.inheritance->renderArea;
    }
}

VulkanCommandList::~VulkanCommandList() {
    RetireFlushedStagingBuffers();
    if (cmdPool_ && device_ && device_->GetVkDevice()) {
        device_->Dp().vkDestroyCommandPool(device_->GetVkDevice(), cmdPool_, nullptr);
        cmdPool_ = VK_NULL_HANDLE;
        cmdBuf_ = VK_NULL_HANDLE;
    }
}

void VulkanCommandList::RetireFlushedStagingBuffers() {
    if (flushedStagingBuffers_.empty()) return;
    std::vector<Handle<Buffer>> toDestroy;
    toDestroy.swap(flushedStagingBuffers_);
    if (device_ && !device_->IsShutdown()) {
        for (auto h : toDestroy) {
            (void)device_->Destroy(h);
        }
    }
}

bool VulkanCommandList::EnsureRecording(const char* op) {
    if (state_ != CommandListState::Recording &&
        state_ != CommandListState::InsideRenderPass) {
        ReportError("validation", std::string(op) + " outside Recording state");
        return false;
    }
    return true;
}

void VulkanCommandList::ReportError(const char* cat, const std::string& msg) {
    hasError_ = true;
    if (lastError_.empty()) lastError_ = msg;
    device_->GetDebugLayer()->ReportMessage(Severity::Error, cat, msg.c_str());
}

Result VulkanCommandList::Begin() {
    if (state_ == CommandListState::Invalid) return Result::Failure(ErrorCode::InvalidState);
    if (state_ == CommandListState::Submitted) return Result::Failure(ErrorCode::AlreadyInUse);
    if (state_ != CommandListState::Initial) return Result::Failure(ErrorCode::InvalidState);
    hasError_ = false;
    lastError_.clear();
    commands_.clear();
    referencedSecondaries_.clear();
    referencedBindlessHeaps_.clear();
    activeBindPoint_ = BindPoint::None;
    boundGraphicsPipeline_ = {};
    boundComputePipeline_ = {};
    boundRtPipeline_ = {};
    hasIndexBuffer_ = false;
    if (level_ == CommandListLevel::Secondary) {
        state_ = CommandListState::InsideRenderPass;
        inRenderPass_ = true;
        currentPassColorFormats_ = inheritedColorFormats_;
        currentPassDepthFormat_ = inheritedDepthFormat_;
        currentPassSampleCount_ = inheritedSampleCount_;
        currentPassDepthReadOnly_ = inheritedDepthReadOnly_;
        currentPassArea_ = inheritedRenderArea_;
    } else {
        state_ = CommandListState::Recording;
        inRenderPass_ = false;
    }
    return Result::Success();
}

Result VulkanCommandList::End() {
    if (state_ == CommandListState::Invalid) return Result::Failure(ErrorCode::InvalidState);
    if (state_ == CommandListState::Submitted) return Result::Failure(ErrorCode::AlreadyInUse);
    if (level_ == CommandListLevel::Primary) {
        if (inRenderPass_ || state_ == CommandListState::InsideRenderPass) {
            return Result::Failure(ErrorCode::InvalidState, "RenderPass still open");
        }
        if (state_ != CommandListState::Recording) return Result::Failure(ErrorCode::InvalidState);
    } else {
        if (state_ != CommandListState::InsideRenderPass) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "Secondary End requires InsideRenderPass state");
        }
    }
    inRenderPass_ = false;
    state_ = CommandListState::Executable;
    return Result::Success();
}

Result VulkanCommandList::Reset() {
    if (state_ == CommandListState::Invalid) return Result::Failure(ErrorCode::InvalidState);
    if (level_ == CommandListLevel::Primary && state_ == CommandListState::InsideRenderPass) {
        return Result::Failure(ErrorCode::InvalidState,
                               "Cannot Reset Primary CommandList while InsideRenderPass");
    }
    if (state_ == CommandListState::Submitted && submittedQueue_ &&
        submittedQueue_->GetCompletedValue() < submittedValue_) {
        return Result::Failure(ErrorCode::AlreadyInUse, "CommandList still in flight");
    }
    RetireFlushedStagingBuffers();
    state_ = CommandListState::Initial;
    submittedQueue_ = nullptr;
    submittedValue_ = 0;
    inRenderPass_ = false;
    hasError_ = false;
    lastError_.clear();
    commands_.clear();
    referencedSecondaries_.clear();
    referencedBindlessHeaps_.clear();
    activeBindPoint_ = BindPoint::None;
    boundGraphicsPipeline_ = {};
    boundComputePipeline_ = {};
    boundRtPipeline_ = {};
    hasIndexBuffer_ = false;
    return Result::Success();
}

void VulkanCommandList::SetPipeline(Handle<Pipeline> h) {
    if (!EnsureRecording("SetPipeline")) return;
    if (queueType_ == QueueType::Copy) {
        ReportError("validation", "SetPipeline forbidden on Copy queue");
        return;
    }
    auto* p = device_->pipelines_.Get(h, device_->GetId());
    if (!p || !p->entry ||
        p->entry->status.load(std::memory_order_acquire) != PipelineStatus::Ready) {
        ReportError("validation", "SetPipeline with invalid or non-Ready pipeline");
        return;
    }
    if (queueType_ == QueueType::Compute && p->entry->type != PipelineType::Compute) {
        ReportError("validation", "Compute queue only allows Compute pipelines");
        return;
    }
    if (p->entry->type == PipelineType::Compute) {
        activeBindPoint_ = BindPoint::Compute;
        boundComputePipeline_ = h;
    } else {
        activeBindPoint_ = BindPoint::Graphics;
        boundGraphicsPipeline_ = h;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetPipeline;
    c.pipeline = h;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetBindingSet(uint32_t slot, Handle<BindingSet> h) {
    if (!EnsureRecording("SetBindingSet")) return;
    if (queueType_ == QueueType::Copy) {
        ReportError("validation", "SetBindingSet unsupported on Copy queue");
        return;
    }
    if (activeBindPoint_ == BindPoint::None) {
        ReportError("binding", "SetBindingSet called before any pipeline is bound");
        return;
    }
    if (!device_->bindingSets_.Get(h, device_->GetId())) {
        ReportError("binding", "Invalid/stale BindingSet handle");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetBindingSet;
    c.u32A = slot;
    c.bindingSet = h;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetBindlessHeap(uint32_t setSlot, uint32_t bindingBase,
                                        Handle<BindlessHeap> h) {
    if (!EnsureRecording("SetBindlessHeap")) return;
    if (!device_->GetCaps().bindless || queueType_ == QueueType::Copy) {
        ReportError("binding", "SetBindlessHeap unsupported on current queue/Caps");
        return;
    }
    if (activeBindPoint_ == BindPoint::None) {
        ReportError("binding", "SetBindlessHeap called before any pipeline is bound");
        return;
    }
    if (!device_->bindlessHeaps_.Get(h, device_->GetId())) {
        ReportError("binding", "Invalid/stale BindlessHeap handle");
        return;
    }
    referencedBindlessHeaps_.push_back(h);
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetBindlessHeap;
    c.bindlessHeap = h;
    c.u32A = setSlot;
    c.u32B = bindingBase;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetPushConstants(uint32_t offset, std::span<const std::byte> data) {
    if (!EnsureRecording("SetPushConstants")) return;
    if (queueType_ == QueueType::Copy || activeBindPoint_ == BindPoint::None) {
        ReportError("validation", "SetPushConstants requires active pipeline on non-Copy queue");
        return;
    }
    if ((offset % 4) != 0 || (data.size() % 4) != 0) {
        ReportError("validation", "SetPushConstants offset and size must be 4-byte aligned");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetPushConstants;
    c.u32A = offset;
    c.pushData.assign(data.begin(), data.end());
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetVertexBuffer(uint32_t slot, Handle<Buffer> h, uint64_t offset) {
    if (!EnsureRecording("SetVertexBuffer")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetVertexBuffer;
    c.u32A = slot;
    c.bufA = h;
    c.offsetA = offset;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetVertexBuffers(uint32_t firstSlot,
                                         std::span<const Handle<Buffer>> buffers,
                                         std::span<const uint64_t> offsets) {
    if (!EnsureRecording("SetVertexBuffers")) return;
    for (size_t i = 0; i < buffers.size() && i < offsets.size(); ++i) {
        SetVertexBuffer(firstSlot + static_cast<uint32_t>(i), buffers[i], offsets[i]);
    }
}

void VulkanCommandList::SetIndexBuffer(Handle<Buffer> h, uint64_t offset, IndexFormat fmt) {
    if (!EnsureRecording("SetIndexBuffer")) return;
    hasIndexBuffer_ = true;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetIndexBuffer;
    c.bufA = h;
    c.offsetA = offset;
    c.u32A = static_cast<uint32_t>(fmt);
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetViewport(const Viewport& vp) {
    if (!EnsureRecording("SetViewport")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetViewport;
    c.viewport = vp;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetScissor(const Rect& sc) {
    if (!EnsureRecording("SetScissor")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetScissor;
    c.scissor = sc;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetStencilReference(uint8_t ref) {
    if (!EnsureRecording("SetStencilReference")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetStencilReference;
    c.u32A = ref;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetBlendConstants(std::span<const float, 4> rgba) {
    if (!EnsureRecording("SetBlendConstants")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetBlendConstants;
    for (int i = 0; i < 4; ++i) c.blendConstants[i] = rgba[i];
    commands_.push_back(std::move(c));
}

void VulkanCommandList::BeginRenderPass(const RenderPassDesc& desc) {
    if (!EnsureRecording("BeginRenderPass")) return;
    if (level_ != CommandListLevel::Primary) {
        ReportError("validation", "Secondary CommandList cannot call BeginRenderPass");
        return;
    }
    if (queueType_ != QueueType::Graphics) {
        ReportError("validation", "BeginRenderPass only allowed on Graphics queue");
        return;
    }
    if (inRenderPass_) {
        ReportError("validation", "Nested BeginRenderPass");
        return;
    }
    if (desc.colorAttachments.empty() && !desc.hasDepthStencil) {
        ReportError("validation", "Empty RenderPass");
        return;
    }
    currentPassColorFormats_.clear();
    currentPassDepthFormat_ = Format::Undefined;
    currentPassSampleCount_ = 1;
    currentPassDepthReadOnly_ = false;
    Extent2D ext{0, 0};
    for (const auto& ca : desc.colorAttachments) {
        auto* tv = device_->textureViews_.Get(ca.view, device_->GetId());
        if (!tv) {
            ReportError("validation", "Invalid RenderPass color attachment view");
            return;
        }
        auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
        if (!tex) {
            ReportError("validation", "RenderPass color attachment texture missing");
            return;
        }
        if (ca.readOnly) {
            ReportError("validation", "Color attachment cannot set readOnly=true (C-53)");
            return;
        }
        if (ca.resolveView.IsValid()) {
            if (!device_->GetCaps().msaaResolve) {
                ReportError("validation", "Color resolveView requires Caps.msaaResolve");
                return;
            }
            auto* rtv = device_->textureViews_.Get(ca.resolveView, device_->GetId());
            auto* rtex = rtv ? device_->textures_.Get(rtv->texture, device_->GetId()) : nullptr;
            if (!rtv || !rtex || tex->info.sampleCount <= 1 || rtex->info.sampleCount != 1 ||
                rtv->format != tv->format) {
                ReportError("validation", "Color resolveView sampleCount/format mismatch (C-29)");
                return;
            }
        }
        currentPassColorFormats_.push_back(tv->format);
        currentPassSampleCount_ = tex->info.sampleCount;
        if (ext.width == 0) {
            ext = {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                   std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)};
        }
    }
    if (desc.hasDepthStencil) {
        const auto& da = desc.depthStencil;
        auto* tv = device_->textureViews_.Get(da.view, device_->GetId());
        if (!tv) {
            ReportError("validation", "Invalid RenderPass depth attachment view");
            return;
        }
        auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
        if (!tex) {
            ReportError("validation", "RenderPass depth attachment texture missing");
            return;
        }
        if (da.readOnly &&
            (da.loadOp != LoadOp::Load || da.storeOp != StoreOp::Store || da.resolveView.IsValid())) {
            ReportError("validation",
                        "readOnly depth/stencil requires LoadOp::Load, StoreOp::Store, no resolveView");
            return;
        }
        if (da.resolveView.IsValid()) {
            if (!device_->GetCaps().msaaResolve || !device_->GetCaps().depthResolve) {
                ReportError("validation", "Depth resolveView requires Caps.depthResolve");
                return;
            }
            if (!Has(tex->info.usage, TextureUsage::Sampled)) {
                ReportError("validation",
                            "Depth resolveView source texture must declare TextureUsage::Sampled (Q-146)");
                return;
            }
            auto* rtv = device_->textureViews_.Get(da.resolveView, device_->GetId());
            auto* rtex = rtv ? device_->textures_.Get(rtv->texture, device_->GetId()) : nullptr;
            if (!rtv || !rtex || tex->info.sampleCount <= 1 || rtex->info.sampleCount != 1 ||
                rtv->format != tv->format || !Has(rtex->info.usage, TextureUsage::DepthStencil)) {
                ReportError("validation", "Depth resolveView invalid target (C-29)");
                return;
            }
        }
        currentPassDepthFormat_ = tv->format;
        currentPassDepthReadOnly_ = da.readOnly;
        currentPassSampleCount_ = tex->info.sampleCount;
        if (ext.width == 0) {
            ext = {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                   std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)};
        }
    }
    currentPassArea_ = desc.renderArea;
    if (currentPassArea_.width == 0 && currentPassArea_.height == 0) {
        currentPassArea_ = {0, 0, ext.width, ext.height};
    }

    inRenderPass_ = true;
    state_ = CommandListState::InsideRenderPass;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::BeginRenderPass;
    c.passColors.assign(desc.colorAttachments.begin(), desc.colorAttachments.end());
    c.passDepth = desc.depthStencil;
    c.hasPassDepth = desc.hasDepthStencil;
    c.passArea = desc.renderArea;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::EndRenderPass() {
    if (!EnsureRecording("EndRenderPass")) return;
    if (level_ != CommandListLevel::Primary) {
        ReportError("validation", "Secondary CommandList cannot call EndRenderPass");
        return;
    }
    if (!inRenderPass_) {
        ReportError("validation", "EndRenderPass without BeginRenderPass");
        return;
    }
    inRenderPass_ = false;
    state_ = CommandListState::Recording;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::EndRenderPass;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::ExecuteSecondary(std::span<CommandList* const> secondaries) {
    if (!EnsureRecording("ExecuteSecondary")) return;
    if (level_ != CommandListLevel::Primary) {
        ReportError("validation", "ExecuteSecondary forbidden inside Secondary CommandList");
        return;
    }
    if (!inRenderPass_) {
        ReportError("validation", "ExecuteSecondary requires active RenderPass");
        return;
    }
    for (CommandList* raw : secondaries) {
        if (!raw) {
            ReportError("validation", "ExecuteSecondary received null CommandList");
            return;
        }
        auto* sec = dynamic_cast<VulkanCommandList*>(raw);
        if (!sec || sec->device_ != device_) {
            ReportError("validation", "ExecuteSecondary received foreign CommandList");
            return;
        }
        if (sec->GetLevel() != CommandListLevel::Secondary) {
            ReportError("validation", "ExecuteSecondary requires Secondary CommandList");
            return;
        }
        if (sec->GetState() != CommandListState::Executable) {
            ReportError("validation", "Secondary CommandList not in Executable state");
            return;
        }
        if (sec->HasRecordingError()) {
            ReportError("validation",
                        "Secondary CommandList has error: " + sec->LastRecordingError());
            return;
        }
        if (sec->inheritedColorFormats_ != currentPassColorFormats_ ||
            sec->inheritedDepthFormat_ != currentPassDepthFormat_ ||
            sec->inheritedSampleCount_ != currentPassSampleCount_ ||
            sec->inheritedDepthReadOnly_ != currentPassDepthReadOnly_) {
            ReportError("validation",
                        "Secondary RenderPassInheritanceDesc mismatches Primary RenderPass");
            return;
        }

        // 进入每个 Secondary 前按通道 renderArea 重置动态视口/裁剪，保持独立录制隔离
        if (currentPassArea_.width > 0 && currentPassArea_.height > 0) {
            VkIrCommand vpCmd{};
            vpCmd.type = VkIrCommand::Type::SetViewport;
            vpCmd.viewport = Viewport{static_cast<float>(currentPassArea_.x),
                                      static_cast<float>(currentPassArea_.y),
                                      static_cast<float>(currentPassArea_.width),
                                      static_cast<float>(currentPassArea_.height),
                                      0.0f,
                                      1.0f};
            commands_.push_back(std::move(vpCmd));

            VkIrCommand scCmd{};
            scCmd.type = VkIrCommand::Type::SetScissor;
            scCmd.scissor = currentPassArea_;
            commands_.push_back(std::move(scCmd));
        }

        for (const auto& scmd : sec->commands_) {
            commands_.push_back(scmd);
        }
        for (const auto& bh : sec->referencedBindlessHeaps_) {
            referencedBindlessHeaps_.push_back(bh);
        }
        referencedSecondaries_.push_back(sec);
    }
}

void VulkanCommandList::Draw(uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) {
    if (!EnsureRecording("Draw")) return;
    if (!inRenderPass_) {
        ReportError("validation", "Draw must be called inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::Draw;
    c.u32A = vc; c.u32B = ic; c.u32C = fv; c.u32D = fi;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DrawIndexed(uint32_t ic, uint32_t inst, uint32_t fi, int32_t vo, uint32_t finst) {
    if (!EnsureRecording("DrawIndexed")) return;
    if (!inRenderPass_) {
        ReportError("validation", "DrawIndexed must be called inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DrawIndexed;
    c.u32A = ic; c.u32B = inst; c.u32C = fi; c.i32A = vo; c.u32D = finst;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DrawIndirect(Handle<Buffer> args, uint64_t off, uint32_t cnt, uint32_t stride) {
    if (!EnsureRecording("DrawIndirect")) return;
    if (!inRenderPass_) {
        ReportError("validation", "DrawIndirect must be called inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DrawIndirect;
    c.bufA = args; c.offsetA = off; c.u32A = cnt; c.u32B = stride;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DrawIndexedIndirect(Handle<Buffer> args, uint64_t off, uint32_t cnt, uint32_t stride) {
    if (!EnsureRecording("DrawIndexedIndirect")) return;
    if (!inRenderPass_) {
        ReportError("validation", "DrawIndexedIndirect must be called inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DrawIndexedIndirect;
    c.bufA = args; c.offsetA = off; c.u32A = cnt; c.u32B = stride;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DrawIndexedIndirectCount(Handle<Buffer> args, uint64_t argsOffset,
                                                 Handle<Buffer> countBuffer, uint64_t countOffset,
                                                 uint32_t maxDrawCount, uint32_t stride) {
    if (!EnsureRecording("DrawIndexedIndirectCount")) return;
    if (!device_->GetCaps().multiDrawIndirectCount) {
        ReportError("validation", "DrawIndexedIndirectCount unsupported by Caps");
        return;
    }
    if (!inRenderPass_) {
        ReportError("validation", "DrawIndexedIndirectCount must be called inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DrawIndexedIndirectCount;
    c.bufA = args;
    c.offsetA = argsOffset;
    c.bufB = countBuffer;
    c.offsetB = countOffset;
    c.u32A = maxDrawCount;
    c.u32B = stride;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
    if (!EnsureRecording("Dispatch")) return;
    if (inRenderPass_) {
        ReportError("validation", "Dispatch forbidden inside RenderPass / Secondary CommandList");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::Dispatch;
    c.u32A = x; c.u32B = y; c.u32C = z;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DispatchIndirect(Handle<Buffer> args, uint64_t off) {
    if (!EnsureRecording("DispatchIndirect")) return;
    if (inRenderPass_) {
        ReportError("validation", "DispatchIndirect forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DispatchIndirect;
    c.bufA = args; c.offsetA = off;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DispatchMesh(uint32_t x, uint32_t y, uint32_t z) {
    if (!EnsureRecording("DispatchMesh")) return;
    const auto& caps = device_->GetCaps();
    if (!caps.meshShader || !inRenderPass_ || queueType_ != QueueType::Graphics) {
        ReportError("validation", "DispatchMesh requires Caps.meshShader inside RenderPass on Graphics queue");
        return;
    }
    auto* p = device_->pipelines_.Get(boundGraphicsPipeline_, device_->GetId());
    if (!p || !p->entry || p->entry->type != PipelineType::Mesh) {
        ReportError("validation", "DispatchMesh requires bound Mesh pipeline");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DispatchMesh;
    c.u32A = x;
    c.u32B = y;
    c.u32C = z;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DispatchMeshIndirect(Handle<Buffer> args, uint64_t offset) {
    if (!EnsureRecording("DispatchMeshIndirect")) return;
    const auto& caps = device_->GetCaps();
    if (!caps.meshShader || !caps.meshShaderIndirect || !inRenderPass_ ||
        queueType_ != QueueType::Graphics) {
        ReportError("validation", "DispatchMeshIndirect unsupported or outside RenderPass");
        return;
    }
    auto* p = device_->pipelines_.Get(boundGraphicsPipeline_, device_->GetId());
    if (!p || !p->entry || p->entry->type != PipelineType::Mesh) {
        ReportError("validation", "DispatchMeshIndirect requires bound Mesh pipeline");
        return;
    }
    auto* b = device_->buffers_.Get(args, device_->GetId());
    if (!b || !Has(b->info.usage, BufferUsage::Indirect) || (offset % 4) != 0 ||
        offset + 12 > b->info.size) {
        ReportError("validation", "Invalid DispatchMeshIndirect args");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DispatchMeshIndirect;
    c.bufA = args;
    c.offsetA = offset;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::SetRayTracingPipeline(Handle<RayTracingPipeline> h) {
    if (!EnsureRecording("SetRayTracingPipeline")) return;
    if (!device_->GetCaps().rayTracing || queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportError("validation", "SetRayTracingPipeline requires Caps.rayTracing outside RenderPass on Graphics queue");
        return;
    }
    auto* rt = device_->rtPipelines_.Get(h, device_->GetId());
    if (!rt || rt->GetStatus() != PipelineStatus::Ready) {
        ReportError("validation", "Invalid or non-Ready RayTracingPipeline");
        return;
    }
    activeBindPoint_ = BindPoint::RayTracing;
    boundRtPipeline_ = h;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetRayTracingPipeline;
    c.rtPipeline = h;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::BuildAccelerationStructure(const AccelerationStructureBuildDesc& desc) {
    if (!EnsureRecording("BuildAccelerationStructure")) return;
    if ((!device_->GetCaps().rayTracing && !device_->GetCaps().rayQuery) ||
        queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportError("validation", "BuildAccelerationStructure precondition failed");
        return;
    }
    auto* dst = device_->accelStructs_.Get(desc.dst, device_->GetId());
    if (!dst) {
        ReportError("validation", "Invalid AccelerationStructure handle");
        return;
    }
    if (desc.mode == AccelerationStructureBuildMode::Update &&
        (!dst->allowUpdate || !device_->GetCaps().rayTracingUpdate)) {
        ReportError("validation", "AS does not allow Update");
        return;
    }
    if (dst->type == AccelerationStructureType::TopLevel) {
        if (desc.mode == AccelerationStructureBuildMode::Build) {
            auto* ib = device_->buffers_.Get(desc.instanceBuffer, device_->GetId());
            if (!ib || !Has(ib->info.usage, BufferUsage::AccelerationStructureInput) ||
                desc.instanceCount == 0 || desc.instanceCount > dst->maxInstanceCount ||
                (desc.instanceOffset % 16) != 0 ||
                desc.instanceOffset + static_cast<uint64_t>(desc.instanceCount) * 64 > ib->info.size) {
                ReportError("validation", "Invalid TLAS instanceBuffer/count/offset");
                return;
            }
        } else {
            bool hasBuf = desc.instanceBuffer.IsValid();
            if (hasBuf != (desc.instanceCount > 0)) {
                ReportError("validation", "TLAS Update requires both or neither instanceBuffer/count");
                return;
            }
            if (hasBuf) {
                if (dst->builtInstanceCount > 0 && desc.instanceCount != dst->builtInstanceCount) {
                    ReportError("validation", "TLAS Update cannot change instanceCount (C-40)");
                    return;
                }
                auto* ib = device_->buffers_.Get(desc.instanceBuffer, device_->GetId());
                if (!ib || !Has(ib->info.usage, BufferUsage::AccelerationStructureInput) ||
                    (desc.instanceOffset % 16) != 0 ||
                    desc.instanceOffset + static_cast<uint64_t>(desc.instanceCount) * 64 >
                        ib->info.size) {
                    ReportError("validation", "Invalid TLAS Update instanceBuffer");
                    return;
                }
            }
        }
    } else {
        if (desc.mode == AccelerationStructureBuildMode::Build) {
            if (desc.geometries.size() != dst->geomSigs.size()) {
                ReportError("validation", "BLAS Build geometry count mismatch");
                return;
            }
        } else if (!desc.geometries.empty() && desc.geometries.size() != dst->geomSigs.size()) {
            ReportError("validation", "BLAS Update geometry count mismatch (C-40)");
            return;
        }
        for (size_t i = 0; i < desc.geometries.size(); ++i) {
            const auto& g = desc.geometries[i];
            const auto& sig = dst->geomSigs[i];
            if (g.kind != sig.kind) {
                ReportError("validation", "BLAS geometry kind mismatch (C-40)");
                return;
            }
            if (g.kind == GeometryDesc::Kind::Triangles) {
                const auto& t = g.triangles;
                auto* vb = device_->buffers_.Get(t.vertexBuffer, device_->GetId());
                if (!vb || !Has(vb->info.usage, BufferUsage::AccelerationStructureInput) ||
                    (t.vertexOffset % 4) != 0 || (t.vertexStride != 12 && t.vertexStride != 16) ||
                    t.vertexCount == 0 || t.vertexCount > sig.maxVertexCount ||
                    t.vertexOffset + static_cast<uint64_t>(t.vertexCount - 1) * t.vertexStride + 12 >
                        vb->info.size) {
                    ReportError("validation", "Invalid BLAS triangle vertex buffer/count");
                    return;
                }
                bool isIndexed = t.indexCount > 0;
                if (isIndexed != sig.indexed || (isIndexed && t.indexFormat != sig.indexFormat)) {
                    ReportError("validation", "BLAS Build/Update cannot change index mode/format");
                    return;
                }
                if (isIndexed) {
                    auto* ib = device_->buffers_.Get(t.indexBuffer, device_->GetId());
                    uint64_t idxAlign = (t.indexFormat == IndexFormat::UInt16) ? 2 : 4;
                    if (!ib || !Has(ib->info.usage, BufferUsage::AccelerationStructureInput) ||
                        (t.indexOffset % idxAlign) != 0 || (t.indexCount % 3) != 0 ||
                        t.indexCount > sig.maxIndexCount ||
                        t.indexOffset + static_cast<uint64_t>(t.indexCount) * idxAlign >
                            ib->info.size) {
                        ReportError("validation", "Invalid BLAS triangle index buffer/count");
                        return;
                    }
                } else if (t.indexBuffer.IsValid() || (t.vertexCount % 3) != 0) {
                    ReportError("validation", "Non-indexed BLAS triangles invalid");
                    return;
                }
                if (desc.mode == AccelerationStructureBuildMode::Update && sig.builtVertexCount > 0 &&
                    (t.vertexCount != sig.builtVertexCount || t.indexCount != sig.builtIndexCount)) {
                    ReportError("validation", "BLAS Update cannot change primitive counts (C-40)");
                    return;
                }
            } else {
                const auto& a = g.aabbs;
                auto* ab = device_->buffers_.Get(a.buffer, device_->GetId());
                if (!ab || !Has(ab->info.usage, BufferUsage::AccelerationStructureInput) ||
                    a.count == 0 || a.count > sig.maxAabbCount || (a.offset % 8) != 0 ||
                    (a.stride % 8) != 0 || a.stride < 24 ||
                    a.offset + static_cast<uint64_t>(a.count - 1) * a.stride + 24 > ab->info.size) {
                    ReportError("validation", "Invalid BLAS AABB buffer/count/stride");
                    return;
                }
                if (desc.mode == AccelerationStructureBuildMode::Update && sig.builtAabbCount > 0 &&
                    a.count != sig.builtAabbCount) {
                    ReportError("validation", "BLAS Update cannot change AABB count (C-40)");
                    return;
                }
            }
        }
    }

    VkIrCommand c{};
    c.type = VkIrCommand::Type::BuildAccelerationStructure;
    c.asDst = desc.dst;
    c.asBuildMode = desc.mode;
    c.asBuildFlags = desc.flags;
    c.bufA = desc.instanceBuffer;
    c.offsetA = desc.instanceOffset;
    c.u32A = desc.instanceCount;
    c.asGeometries.assign(desc.geometries.begin(), desc.geometries.end());
    commands_.push_back(std::move(c));
}

void VulkanCommandList::CopyAccelerationStructure(Handle<AccelerationStructure> dstH,
                                                  Handle<AccelerationStructure> srcH,
                                                  AccelerationStructureCopyMode mode) {
    if (!EnsureRecording("CopyAccelerationStructure")) return;
    if ((!device_->GetCaps().rayTracing && !device_->GetCaps().rayQuery) ||
        queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportError("validation", "CopyAccelerationStructure precondition failed");
        return;
    }
    auto* dst = device_->accelStructs_.Get(dstH, device_->GetId());
    auto* src = device_->accelStructs_.Get(srcH, device_->GetId());
    if (!dst || !src || dst->type != src->type) {
        ReportError("validation", "Invalid dst/src AccelerationStructure in Copy");
        return;
    }
    if (mode == AccelerationStructureCopyMode::Clone) {
        if (dst->sizeBytes < src->sizeBytes || (dst->allowUpdate && !src->allowUpdate) ||
            (dst->allowCompaction && !src->allowCompaction)) {
            ReportError("validation", "Clone target size or flags incompatible with src");
            return;
        }
    } else {
        if (!device_->GetCaps().rayTracingCompaction || !dst->isCompactTarget ||
            dst->compactSource != srcH) {
            ReportError("validation", "Compact target invalid or compactSource mismatch");
            return;
        }
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::CopyAccelerationStructure;
    c.asDst = dstH;
    c.asSrc = srcH;
    c.asCopyMode = mode;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DispatchRays(const DispatchRaysDesc& desc) {
    if (!EnsureRecording("DispatchRays")) return;
    if (!device_->GetCaps().rayTracing || queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportError("validation", "DispatchRays must be outside RenderPass on Graphics queue");
        return;
    }
    if (!boundRtPipeline_.IsValid()) {
        ReportError("validation", "DispatchRays requires bound RayTracingPipeline (C-42)");
        return;
    }
    auto* sbt = device_->sbts_.Get(desc.sbt, device_->GetId());
    if (!sbt || !sbt->IsBuilt() || sbt->pipeline != boundRtPipeline_) {
        ReportError("validation", "DispatchRays SBT unbuilt or pipeline mismatch (C-42)");
        return;
    }
    if (desc.width == 0 || desc.height == 0 || desc.depth == 0) {
        ReportError("validation", "DispatchRays dimensions must be > 0");
        return;
    }
    uint64_t totalInv = static_cast<uint64_t>(desc.width) * desc.height * desc.depth;
    if (device_->GetCaps().maxRayDispatchInvocations != kUnlimited &&
        totalInv > device_->GetCaps().maxRayDispatchInvocations) {
        ReportError("validation", "DispatchRays invocations exceed Caps");
        return;
    }
    if (desc.rayGenIndex >= sbt->GetRecordCount(SbtRegion::RayGen)) {
        ReportError("validation", "DispatchRays rayGenIndex out of bounds");
        return;
    }
    auto checkRegionIdx = [&](SbtRegion reg, uint32_t idx) -> bool {
        uint32_t cnt = sbt->GetRecordCount(reg);
        if (cnt == 0) return idx == 0;
        return idx < cnt;
    };
    if (!checkRegionIdx(SbtRegion::Miss, desc.missIndex) ||
        !checkRegionIdx(SbtRegion::Hit, desc.hitGroupIndex) ||
        !checkRegionIdx(SbtRegion::Callable, desc.callableIndex)) {
        ReportError("validation", "DispatchRays region index out of bounds");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DispatchRays;
    c.sbt = desc.sbt;
    c.u32A = desc.width;
    c.u32B = desc.height;
    c.u32C = desc.depth;
    c.offsetA = (static_cast<uint64_t>(desc.missIndex) << 32u) | desc.rayGenIndex;
    c.offsetB = (static_cast<uint64_t>(desc.callableIndex) << 32u) | desc.hitGroupIndex;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::DispatchRaysIndirect(const DispatchRaysIndirectDesc& desc) {
    if (!EnsureRecording("DispatchRaysIndirect")) return;
    if (!device_->GetCaps().rayTracing || !device_->GetCaps().rayTracingIndirect ||
        queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportError("validation", "DispatchRaysIndirect unsupported or inside RenderPass");
        return;
    }
    if (!boundRtPipeline_.IsValid()) {
        ReportError("validation", "DispatchRaysIndirect requires bound RayTracingPipeline (C-42)");
        return;
    }
    auto* sbt = device_->sbts_.Get(desc.sbt, device_->GetId());
    if (!sbt || !sbt->IsBuilt() || sbt->pipeline != boundRtPipeline_) {
        ReportError("validation", "DispatchRaysIndirect SBT unbuilt or pipeline mismatch");
        return;
    }
    auto* args = device_->buffers_.Get(desc.args, device_->GetId());
    if (!args || !Has(args->info.usage, BufferUsage::Indirect) ||
        !Has(args->info.usage, BufferUsage::Storage) || (desc.argsOffset % 4) != 0 ||
        desc.argsOffset + 12 > args->info.size) {
        ReportError("validation",
                    "DispatchRaysIndirect args must have Indirect|Storage usage and 4B alignment (Q-132)");
        return;
    }
    if (desc.rayGenIndex >= sbt->GetRecordCount(SbtRegion::RayGen)) {
        ReportError("validation", "DispatchRaysIndirect rayGenIndex out of bounds");
        return;
    }
    auto checkRegionIdx = [&](SbtRegion reg, uint32_t idx) -> bool {
        uint32_t cnt = sbt->GetRecordCount(reg);
        if (cnt == 0) return idx == 0;
        return idx < cnt;
    };
    if (!checkRegionIdx(SbtRegion::Miss, desc.missIndex) ||
        !checkRegionIdx(SbtRegion::Hit, desc.hitGroupIndex) ||
        !checkRegionIdx(SbtRegion::Callable, desc.callableIndex)) {
        ReportError("validation", "DispatchRaysIndirect region index out of bounds");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::DispatchRaysIndirect;
    c.sbt = desc.sbt;
    c.bufA = desc.args;
    c.offsetA = desc.argsOffset;
    c.u32A = desc.rayGenIndex;
    c.u32B = desc.missIndex;
    c.u32C = desc.hitGroupIndex;
    c.u32D = desc.callableIndex;
    commands_.push_back(std::move(c));
}

void VulkanCommandList::CopyBuffer(Handle<Buffer> dst, uint64_t dstOff, Handle<Buffer> src,
                                   uint64_t srcOff, uint64_t size) {
    if (!EnsureRecording("CopyBuffer")) return;
    if (inRenderPass_) {
        ReportError("validation", "CopyBuffer forbidden inside RenderPass / Secondary CommandList");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::CopyBuffer;
    c.bufA = dst; c.bufB = src; c.offsetA = dstOff; c.offsetB = srcOff; c.size = size;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::CopyTexture(const CopyTextureDesc& d) {
    if (!EnsureRecording("CopyTexture")) return;
    if (inRenderPass_) {
        ReportError("validation", "CopyTexture forbidden inside RenderPass / Secondary CommandList");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::CopyTexture;
    c.copyTex = d;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::CopyBufferToTexture(const CopyBufferTextureDesc& d) {
    if (!EnsureRecording("CopyBufferToTexture")) return;
    if (inRenderPass_) {
        ReportError("validation", "CopyBufferToTexture forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::CopyBufferToTexture;
    c.copyBufTex = d;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::CopyTextureToBuffer(const CopyBufferTextureDesc& d) {
    if (!EnsureRecording("CopyTextureToBuffer")) return;
    if (inRenderPass_) {
        ReportError("validation", "CopyTextureToBuffer forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::CopyTextureToBuffer;
    c.copyBufTex = d;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::ResolveTexture(const ResolveTextureDesc& d) {
    if (!EnsureRecording("ResolveTexture")) return;
    if (inRenderPass_) {
        ReportError("validation", "ResolveTexture forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::ResolveTexture;
    c.resolveTex = d;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::ClearRenderTarget(Handle<TextureView> view, const ClearValue& cv) {
    if (!EnsureRecording("ClearRenderTarget")) return;
    if (inRenderPass_) {
        ReportError("validation", "ClearRenderTarget forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::ClearRenderTarget;
    c.viewA = view; c.clearValue = cv;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::ClearDepthStencil(Handle<TextureView> view, float d, uint8_t s) {
    if (!EnsureRecording("ClearDepthStencil")) return;
    if (inRenderPass_) {
        ReportError("validation", "ClearDepthStencil forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::ClearDepthStencil;
    c.viewA = view; c.clearDepth = d; c.clearStencil = s;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::ClearBuffer(Handle<Buffer> buf, uint64_t off, uint64_t sz, uint32_t val) {
    if (!EnsureRecording("ClearBuffer")) return;
    if (inRenderPass_) {
        ReportError("validation", "ClearBuffer forbidden inside RenderPass");
        return;
    }
    auto* b = device_->buffers_.Get(buf, device_->GetId());
    if (!b) return;
    uint64_t resolved = (sz == 0) ? (b->info.size - off) : sz;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::ClearBuffer;
    c.bufA = buf; c.offsetA = off; c.size = resolved; c.u32A = val;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::ResetQueryPool(Handle<QueryPool> qp, uint32_t first, uint32_t count) {
    if (!EnsureRecording("ResetQueryPool")) return;
    if (inRenderPass_) {
        ReportError("validation", "ResetQueryPool forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::ResetQueryPool;
    c.queryPool = qp; c.u32A = first; c.u32B = count;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::BeginQuery(Handle<QueryPool> qp, uint32_t idx) {
    if (!EnsureRecording("BeginQuery")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::BeginQuery;
    c.queryPool = qp; c.u32A = idx;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::EndQuery(Handle<QueryPool> qp, uint32_t idx) {
    if (!EnsureRecording("EndQuery")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::EndQuery;
    c.queryPool = qp; c.u32A = idx;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::WriteTimestamp(Handle<QueryPool> qp, uint32_t idx, TimestampPoint pt) {
    if (!EnsureRecording("WriteTimestamp")) return;
    if (inRenderPass_) {
        ReportError("validation", "WriteTimestamp forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::WriteTimestamp;
    c.queryPool = qp; c.u32A = idx; c.tsPoint = pt;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::PrepareForPresent(Handle<SwapChain> sc, uint32_t imgIdx) {
    if (!EnsureRecording("PrepareForPresent")) return;
    if (inRenderPass_) {
        ReportError("validation", "PrepareForPresent forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::PrepareForPresent;
    c.swapChain = sc; c.u32A = imgIdx;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::ResourceBarrier(const BarrierDesc& b) {
    if (!EnsureRecording("ResourceBarrier")) return;
    if (inRenderPass_) {
        ReportError("validation", "ResourceBarrier forbidden inside RenderPass");
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::ResourceBarrier;
    c.barrier = b;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::ResourceBarriers(std::span<const BarrierDesc> bs) {
    for (const auto& b : bs) ResourceBarrier(b);
}
void VulkanCommandList::BeginDebugLabel(const char* name) {
    if (state_ != CommandListState::Recording && state_ != CommandListState::InsideRenderPass) {
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::BeginDebugLabel;
    c.debugLabel = name ? name : "";
    commands_.push_back(std::move(c));
}
void VulkanCommandList::EndDebugLabel() {
    if (state_ != CommandListState::Recording && state_ != CommandListState::InsideRenderPass) {
        return;
    }
    VkIrCommand c{};
    c.type = VkIrCommand::Type::EndDebugLabel;
    commands_.push_back(std::move(c));
}

// ============================================================================
// VulkanUploadManager / VulkanReadbackManager
// ============================================================================
VulkanUploadManager::~VulkanUploadManager() = default;

void VulkanUploadManager::DestroyPendingStaging() {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.clear();
    pendingBytes_.store(0, std::memory_order_release);
}

Result VulkanUploadManager::UploadBuffer(const UploadBufferDesc& desc,
                                         std::span<const std::byte> data) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    auto* dst = device_->buffers_.Get(desc.buffer, device_->GetId());
    if (!dst || dst->info.memory != MemoryType::GpuOnly || !Has(dst->info.usage, BufferUsage::CopyDst)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid UploadBuffer target");
    }
    uint64_t sz = (desc.size == 0) ? data.size() : desc.size;
    if (sz == 0 || sz != data.size() || (desc.offset % 4) != 0 || (sz % 4) != 0 ||
        desc.offset + sz > dst->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadBuffer alignment/size invalid");
    }

    Handle<Buffer> staging{};
    r = device_->CreateBuffer({sz, BufferUsage::CopySrc, MemoryType::Upload}, staging);
    if (!r.ok()) return r;
    void* mapped = nullptr;
    r = device_->MapBuffer(staging, &mapped);
    if (!r.ok()) {
        (void)device_->Destroy(staging);
        return r;
    }
    std::memcpy(mapped, data.data(), static_cast<size_t>(sz));
    device_->UnmapBuffer(staging);

    std::lock_guard<std::mutex> lock(mutex_);
    PendingOp op{};
    op.isBuffer = true;
    op.stagingBuf = staging;
    op.dstBuf = desc.buffer;
    op.dstOffset = desc.offset;
    op.size = sz;
    pending_.push_back(op);
    pendingBytes_.fetch_add(sz, std::memory_order_acq_rel);
    return Result::Success();
}

Result VulkanUploadManager::UploadTexture(const UploadTextureDesc& desc) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!desc.data) return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture data null");
    auto* tex = device_->textures_.Get(desc.texture, device_->GetId());
    if (!tex || tex->info.sampleCount != 1 || !Has(tex->info.usage, TextureUsage::CopyDst)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid UploadTexture target");
    }
    FormatInfo fi = GetStaticFormatInfo(tex->info.format, desc.aspect);
    if (fi.bytesPerBlock == 0) return Result::Failure(ErrorCode::InvalidArgument, "Invalid aspect");

    Extent3D mipExt{std::max<uint32_t>(1, tex->info.extent.width >> desc.mip),
                    std::max<uint32_t>(1, tex->info.extent.height >> desc.mip),
                    std::max<uint32_t>(1, tex->info.extent.depth >> desc.mip)};
    Extent3D ext = (desc.extent.width == 0 && desc.extent.height == 0 && desc.extent.depth == 1)
                       ? mipExt
                       : desc.extent;
    uint64_t bx = (ext.width + fi.blockExtent.width - 1) / fi.blockExtent.width;
    uint64_t by = (ext.height + fi.blockExtent.height - 1) / fi.blockExtent.height;
    uint64_t tightRow = bx * fi.bytesPerBlock;
    uint64_t rowPitch = (desc.rowPitch == 0) ? tightRow : desc.rowPitch;
    uint64_t totalBytes = rowPitch * by * ext.depth;
    if (desc.dataSize < totalBytes) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture dataSize too small");
    }

    Handle<Buffer> staging{};
    r = device_->CreateBuffer({totalBytes, BufferUsage::CopySrc, MemoryType::Upload}, staging);
    if (!r.ok()) return r;
    void* mapped = nullptr;
    r = device_->MapBuffer(staging, &mapped);
    if (!r.ok()) {
        (void)device_->Destroy(staging);
        return r;
    }
    std::memcpy(mapped, desc.data, static_cast<size_t>(totalBytes));
    device_->UnmapBuffer(staging);

    PendingOp op{};
    op.isBuffer = false;
    op.stagingBuf = staging;
    op.dstTex = desc.texture;
    op.size = totalBytes;
    op.texCopy.buffer = staging;
    op.texCopy.bufferOffset = 0;
    op.texCopy.rowPitch = (rowPitch == tightRow) ? 0 : rowPitch;
    op.texCopy.texture = desc.texture;
    op.texCopy.range = {desc.mip, 1, desc.arrayLayer, 1};
    op.texCopy.aspect = desc.aspect;
    op.texCopy.extent = ext;

    std::lock_guard<std::mutex> lock(mutex_);
    pending_.push_back(op);
    pendingBytes_.fetch_add(totalBytes, std::memory_order_acq_rel);
    return Result::Success();
}

Result VulkanUploadManager::Flush(CommandList& list) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    auto* cl = dynamic_cast<VulkanCommandList*>(&list);
    if (!cl || cl->GetState() != CommandListState::Recording || cl->IsInRenderPass()) {
        return Result::Failure(ErrorCode::InvalidState, "Flush requires Recording outside RenderPass");
    }
    std::vector<PendingOp> batch;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_.empty()) return Result::Success();
        batch.swap(pending_);
        pendingBytes_.store(0, std::memory_order_release);
    }
    for (const auto& op : batch) {
        if (op.isBuffer) {
            cl->CopyBuffer(op.dstBuf, op.dstOffset, op.stagingBuf, 0, op.size);
        } else {
            cl->CopyBufferToTexture(op.texCopy);
        }
        // 将 stagingBuf 绑定至该特定 CommandList，仅在该 CommandList 完成 vkQueueSubmit2 后按水位延迟回收
        cl->AddFlushedStagingBuffer(op.stagingBuf);
    }
    return Result::Success();
}

Result VulkanReadbackManager::Enqueue(CommandList& list, const ReadbackDesc& desc,
                                      ReadbackTicket* out) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!out) return Result::Failure(ErrorCode::InvalidArgument);
    *out = {};
    auto* cl = dynamic_cast<VulkanCommandList*>(&list);
    if (!cl || cl->GetState() != CommandListState::Recording || cl->IsInRenderPass()) {
        return Result::Failure(ErrorCode::InvalidState);
    }
    auto* buf = device_->buffers_.Get(desc.stagingBuffer, device_->GetId());
    if (!buf || buf->info.memory != MemoryType::Readback ||
        !Has(buf->info.usage, BufferUsage::CopyDst)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid Readback stagingBuffer");
    }

    if (desc.srcBuffer.IsValid()) {
        auto* src = device_->buffers_.Get(desc.srcBuffer, device_->GetId());
        if (!src || !Has(src->info.usage, BufferUsage::CopySrc) || desc.srcSize == 0 ||
            desc.srcOffset + desc.srcSize > src->info.size ||
            desc.bufferOffset + desc.srcSize > buf->info.size) {
            return Result::Failure(ErrorCode::InvalidArgument, "Invalid buffer ReadbackDesc");
        }
        list.CopyBuffer(desc.stagingBuffer, desc.bufferOffset, desc.srcBuffer, desc.srcOffset,
                        desc.srcSize);
        out->stagingBuffer = desc.stagingBuffer;
        out->bufferOffset = desc.bufferOffset;
        out->size = desc.srcSize;
        out->stagingSize = desc.srcSize;
        out->rowPitch = 0;
        out->tightRowBytes = 0;
        out->rowCount = 1;
        out->extent = {1, 1, 1};
        return Result::Success();
    }

    auto* tex = device_->textures_.Get(desc.texture, device_->GetId());
    if (!tex || !Has(tex->info.usage, TextureUsage::CopySrc)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid ReadbackDesc");
    }
    FormatInfo fi = GetStaticFormatInfo(tex->info.format, desc.aspect);
    if (fi.bytesPerBlock == 0) return Result::Failure(ErrorCode::InvalidArgument);

    Extent3D mipExt{std::max<uint32_t>(1, tex->info.extent.width >> desc.mip),
                    std::max<uint32_t>(1, tex->info.extent.height >> desc.mip),
                    std::max<uint32_t>(1, tex->info.extent.depth >> desc.mip)};
    Extent3D ext = (desc.extent.width == 0 && desc.extent.height == 0 && desc.extent.depth == 1)
                       ? mipExt
                       : desc.extent;
    uint32_t bx = (ext.width + fi.blockExtent.width - 1) / fi.blockExtent.width;
    uint32_t by = (ext.height + fi.blockExtent.height - 1) / fi.blockExtent.height;
    uint32_t tightRow = bx * fi.bytesPerBlock;
    uint64_t rowPitch = desc.rowPitch;
    uint64_t totalRows = static_cast<uint64_t>(by) * ext.depth;
    uint64_t tightSize = static_cast<uint64_t>(tightRow) * totalRows;
    uint64_t stagingSize =
        (rowPitch == 0) ? tightSize : ((totalRows - 1) * rowPitch + tightRow);
    if (desc.bufferOffset + stagingSize > buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "Staging buffer too small");
    }

    CopyBufferTextureDesc cdesc{};
    cdesc.buffer = desc.stagingBuffer;
    cdesc.bufferOffset = desc.bufferOffset;
    cdesc.rowPitch = rowPitch;
    cdesc.texture = desc.texture;
    cdesc.range = {desc.mip, 1, desc.arrayLayer, 1};
    cdesc.textureOffset = desc.textureOffset;
    cdesc.aspect = desc.aspect;
    cdesc.extent = ext;
    cl->CopyTextureToBuffer(cdesc);

    out->stagingBuffer = desc.stagingBuffer;
    out->bufferOffset = desc.bufferOffset;
    out->size = tightSize;
    out->stagingSize = stagingSize;
    out->rowPitch = rowPitch;
    out->tightRowBytes = tightRow;
    out->rowCount = by;
    out->extent = ext;
    return Result::Success();
}

Result VulkanReadbackManager::Register(const SubmissionToken& ready, ReadbackTicket& ticket) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!device_->IsIssuedQueueSubmitToken(ready) || ticket.ready.IsValid() || ticket.size == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid Readback Register");
    }
    ticket.ready = ready;
    return Result::Success();
}

Result VulkanReadbackManager::WaitFor(const ReadbackTicket& ticket, std::span<std::byte> out,
                                      uint64_t timeoutNs) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!device_->IsIssuedQueueSubmitToken(ticket.ready) || out.size() < ticket.size) {
        return Result::Failure(ErrorCode::InvalidArgument);
    }
    if (!device_->IsTokenComplete(ticket.ready)) {
        if (timeoutNs == 0) return Result::Failure(ErrorCode::NotReady);
        r = device_->WaitForToken(ticket.ready, timeoutNs);
        if (!r.ok()) return r;
    }
    auto* buf = device_->buffers_.Get(ticket.stagingBuffer, device_->GetId());
    if (!buf) return Result::Failure(ErrorCode::StaleHandle);

    void* mapped = nullptr;
    VkResult vr = device_->Dp().vkMapMemory(device_->GetVkDevice(), buf->memory, 0, VK_WHOLE_SIZE,
                                            0, &mapped);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkMapMemory(Readback)");
    const auto* srcBytes = static_cast<const std::byte*>(mapped) + ticket.bufferOffset;
    if (ticket.rowPitch == 0) {
        std::memcpy(out.data(), srcBytes, static_cast<size_t>(ticket.size));
    } else {
        uint64_t totalRows = static_cast<uint64_t>(ticket.rowCount) * ticket.extent.depth;
        for (uint64_t row = 0; row < totalRows; ++row) {
            std::memcpy(out.data() + row * ticket.tightRowBytes, srcBytes + row * ticket.rowPitch,
                        ticket.tightRowBytes);
        }
    }
    device_->Dp().vkUnmapMemory(device_->GetVkDevice(), buf->memory);
    return Result::Success();
}

// ============================================================================
// VulkanTransientPool（基于 VkDeviceMemory 别名绑定）
// ============================================================================
VulkanTransientPool::VulkanTransientPool(VulkanDevice* device, const TransientPoolDesc& desc)
    : device_(device), desc_(desc) {}

VulkanTransientPool::~VulkanTransientPool() {
    ForceFinalizeOnDestroy();
    for (auto& c : chunks_) {
        if (c.memory && device_ && device_->GetVkDevice()) {
            device_->Dp().vkFreeMemory(device_->GetVkDevice(), c.memory, nullptr);
            c.memory = VK_NULL_HANDLE;
        }
    }
    chunks_.clear();
}

bool VulkanTransientPool::IsChunkIdleFromPriorFrames(const MemoryChunk& c) const {
    for (uint32_t i = 0; i < c.inFlightWatermarkCount && i < kMaxQueues; ++i) {
        if (c.inFlightWatermarks[i].queue &&
            c.inFlightWatermarks[i].queue->GetCompletedValue() < c.inFlightWatermarks[i].value) {
            return false;
        }
    }
    return true;
}

void VulkanTransientPool::BeginFrame(uint64_t) {
    frameActive_ = true;
    declaredPasses_ = 0;
    syncGraphDeclared_ = false;
    passActive_ = 0;
    nextPass_ = 1;
    liveTextures_ = 0;
    liveBuffers_ = 0;
    reachability_.Reset();
    for (auto& c : chunks_) {
        c.usedSets.clear();
        c.usedInCurrentFrame = false;
    }
}

Result VulkanTransientPool::DeclarePasses(uint32_t passCount) {
    if (!frameActive_ || declaredPasses_ != 0 || liveTextures_ > 0 || liveBuffers_ > 0) {
        return Result::Failure(ErrorCode::InvalidState);
    }
    if (passCount == 0) return Result::Failure(ErrorCode::InvalidArgument);
    Result r = reachability_.ConfigureLinear(passCount);
    if (!r.ok()) return r;
    declaredPasses_ = passCount;
    return Result::Success();
}

Result VulkanTransientPool::DeclarePassSyncGraph(std::span<const TransientPassSyncEdge> edges) {
    if (!frameActive_ || declaredPasses_ == 0 || syncGraphDeclared_ || liveTextures_ > 0 ||
        liveBuffers_ > 0) {
        return Result::Failure(
            ErrorCode::InvalidState,
            "DeclarePassSyncGraph must be called once after DeclarePasses and before Acquire");
    }
    Result r = reachability_.ConfigureSyncGraph(declaredPasses_, edges);
    if (!r.ok()) return r;
    syncGraphDeclared_ = true;
    return Result::Success();
}

uint32_t VulkanTransientPool::BeginPass() {
    ++passActive_;
    return nextPass_++;
}

void VulkanTransientPool::EndPass() {
    if (passActive_ > 0) --passActive_;
}

Result VulkanTransientPool::AcquireBuffer(const TransientBufferDesc& d, Handle<Buffer>& out) {
    out = {};
    if (!frameActive_ || declaredPasses_ == 0) return Result::Failure(ErrorCode::InvalidState);
    TransientPassReachability::ResourceUseSet useSet{};
    Result ur = reachability_.BuildUseSet(d.firstUse, d.lastUse, d.usePasses, useSet);
    if (!ur.ok()) return ur;
    if (d.desc.size == 0 || d.desc.memory != MemoryType::GpuOnly ||
        d.desc.sharing != SharingMode::Exclusive ||
        d.desc.initialState != ResourceState::Undefined) {
        return Result::Failure(ErrorCode::InvalidArgument);
    }
    if (desc_.maxLiveBuffers != kUnlimited && liveBuffers_ >= desc_.maxLiveBuffers) {
        return Result::Failure(ErrorCode::OutOfMemory);
    }

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = d.desc.size;
    bci.usage = ToVkBufferUsage(d.desc.usage);
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer vkBuf = VK_NULL_HANDLE;
    VkResult vr = device_->Dp().vkCreateBuffer(device_->GetVkDevice(), &bci, nullptr, &vkBuf);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateBuffer(Transient)");

    VkMemoryRequirements req{};
    device_->Dp().vkGetBufferMemoryRequirements(device_->GetVkDevice(), vkBuf, &req);
    uint32_t memIdx =
        device_->FindMemoryTypeIndex(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    // 寻找无帧间在飞冲突且满足 DAG 可达性约束的已有 VkDeviceMemory 别名块
    MemoryChunk* chosen = nullptr;
    bool aliased = false;
    for (auto& c : chunks_) {
        if (c.memoryTypeIndex != memIdx || c.sizeBytes < req.size) continue;
        if (!c.usedInCurrentFrame && !IsChunkIdleFromPriorFrames(c)) continue;
        bool conflict = false;
        for (const auto& existing : c.usedSets) {
            if (!reachability_.CanAlias(useSet, existing)) {
                conflict = true;
                break;
            }
        }
        if (!conflict) {
            if (!chosen || c.sizeBytes < chosen->sizeBytes) {
                chosen = &c;
                aliased = !c.usedSets.empty();
            }
        }
    }
    if (!chosen) {
        if (desc_.budgetBytes > 0 && currentBytes_ + req.size > desc_.budgetBytes) {
            device_->Dp().vkDestroyBuffer(device_->GetVkDevice(), vkBuf, nullptr);
            return Result::Failure(ErrorCode::OutOfMemory, "TransientPool budget exceeded");
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memIdx;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        vr = device_->Dp().vkAllocateMemory(device_->GetVkDevice(), &mai, nullptr, &mem);
        if (vr != VK_SUCCESS) {
            device_->Dp().vkDestroyBuffer(device_->GetVkDevice(), vkBuf, nullptr);
            return VkResultToRhi(vr, "vkAllocateMemory(Transient)");
        }
        MemoryChunk nc{};
        nc.memory = mem;
        nc.sizeBytes = req.size;
        nc.memoryTypeIndex = memIdx;
        chunks_.push_back(std::move(nc));
        chosen = &chunks_.back();
        currentBytes_ += req.size;
        uint64_t prev = peakBytes_.load();
        if (currentBytes_ > prev) peakBytes_.store(currentBytes_);
    }

    vr = device_->Dp().vkBindBufferMemory(device_->GetVkDevice(), vkBuf, chosen->memory, 0);
    if (vr != VK_SUCCESS) {
        device_->Dp().vkDestroyBuffer(device_->GetVkDevice(), vkBuf, nullptr);
        return VkResultToRhi(vr, "vkBindBufferMemory(Transient)");
    }
    chosen->usedSets.push_back(std::move(useSet));
    chosen->usedInCurrentFrame = true;

    auto obj = std::make_unique<VkBufferObj>();
    obj->buffer = vkBuf;
    obj->memory = chosen->memory;
    obj->ownsMemory = false;  // 内存归池拥有
    obj->info.size = d.desc.size;
    obj->info.usage = d.desc.usage;
    obj->info.memory = MemoryType::GpuOnly;
    obj->isTransient = true;
    obj->isAliasedReuse = aliased;
    out = device_->buffers_.Allocate(device_->GetId(), std::move(obj), true, false);
    ++liveBuffers_;
    frameBuffers_.push_back(out);
    return Result::Success();
}

Result VulkanTransientPool::AcquireTexture(const TransientTextureDesc& d, Handle<Texture>& out) {
    out = {};
    if (!frameActive_ || declaredPasses_ == 0) return Result::Failure(ErrorCode::InvalidState);
    TransientPassReachability::ResourceUseSet useSet{};
    Result ur = reachability_.BuildUseSet(d.firstUse, d.lastUse, d.usePasses, useSet);
    if (!ur.ok()) return ur;
    if (d.desc.memory != MemoryType::GpuOnly || d.desc.sharing != SharingMode::Exclusive ||
        Has(d.desc.usage, TextureUsage::Present) ||
        d.desc.initialState != ResourceState::Undefined) {
        return Result::Failure(ErrorCode::InvalidArgument);
    }
    if (desc_.maxLiveTextures != kUnlimited && liveTextures_ >= desc_.maxLiveTextures) {
        return Result::Failure(ErrorCode::OutOfMemory);
    }

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.flags = VK_IMAGE_CREATE_ALIAS_BIT;
    ici.imageType = ToVkImageType(d.desc.type);
    ici.format = ToVkFormat(d.desc.format);
    ici.extent = {d.desc.extent.width, d.desc.extent.height, d.desc.extent.depth};
    ici.mipLevels = d.desc.mipLevels;
    ici.arrayLayers = d.desc.arrayLayers;
    ici.samples = static_cast<VkSampleCountFlagBits>(d.desc.sampleCount);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = ToVkImageUsage(d.desc.usage);
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    VkResult vr = device_->Dp().vkCreateImage(device_->GetVkDevice(), &ici, nullptr, &img);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateImage(Transient)");

    VkMemoryRequirements req{};
    device_->Dp().vkGetImageMemoryRequirements(device_->GetVkDevice(), img, &req);
    uint32_t memIdx =
        device_->FindMemoryTypeIndex(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    MemoryChunk* chosen = nullptr;
    bool aliased = false;
    for (auto& c : chunks_) {
        if (c.memoryTypeIndex != memIdx || c.sizeBytes < req.size) continue;
        if (!c.usedInCurrentFrame && !IsChunkIdleFromPriorFrames(c)) continue;
        bool conflict = false;
        for (const auto& existing : c.usedSets) {
            if (!reachability_.CanAlias(useSet, existing)) {
                conflict = true;
                break;
            }
        }
        if (!conflict) {
            if (!chosen || c.sizeBytes < chosen->sizeBytes) {
                chosen = &c;
                aliased = !c.usedSets.empty();
            }
        }
    }
    if (!chosen) {
        if (desc_.budgetBytes > 0 && currentBytes_ + req.size > desc_.budgetBytes) {
            device_->Dp().vkDestroyImage(device_->GetVkDevice(), img, nullptr);
            return Result::Failure(ErrorCode::OutOfMemory, "TransientPool budget exceeded");
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memIdx;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        vr = device_->Dp().vkAllocateMemory(device_->GetVkDevice(), &mai, nullptr, &mem);
        if (vr != VK_SUCCESS) {
            device_->Dp().vkDestroyImage(device_->GetVkDevice(), img, nullptr);
            return VkResultToRhi(vr, "vkAllocateMemory(TransientImage)");
        }
        MemoryChunk nc{};
        nc.memory = mem;
        nc.sizeBytes = req.size;
        nc.memoryTypeIndex = memIdx;
        chunks_.push_back(std::move(nc));
        chosen = &chunks_.back();
        currentBytes_ += req.size;
        uint64_t prev = peakBytes_.load();
        if (currentBytes_ > prev) peakBytes_.store(currentBytes_);
    }

    vr = device_->Dp().vkBindImageMemory(device_->GetVkDevice(), img, chosen->memory, 0);
    if (vr != VK_SUCCESS) {
        device_->Dp().vkDestroyImage(device_->GetVkDevice(), img, nullptr);
        return VkResultToRhi(vr, "vkBindImageMemory(Transient)");
    }
    chosen->usedSets.push_back(std::move(useSet));
    chosen->usedInCurrentFrame = true;

    auto obj = std::make_unique<VkTextureObj>();
    obj->image = img;
    obj->memory = chosen->memory;
    obj->ownsMemory = false;
    obj->info.format = d.desc.format;
    obj->info.type = d.desc.type;
    obj->info.extent = d.desc.extent;
    obj->info.mipLevels = d.desc.mipLevels;
    obj->info.arrayLayers = d.desc.arrayLayers;
    obj->info.sampleCount = d.desc.sampleCount;
    obj->info.usage = d.desc.usage;
    obj->isTransient = true;
    obj->isAliasedReuse = aliased;
    out = device_->textures_.Allocate(device_->GetId(), std::move(obj), true, false);
    {
        std::lock_guard<std::mutex> stLock(device_->stateMutex_);
        for (auto it = device_->transientInitializedSubresources_.begin();
             it != device_->transientInitializedSubresources_.end();) {
            if (it->resourceSlot == out.index) {
                it = device_->transientInitializedSubresources_.erase(it);
            } else {
                ++it;
            }
        }
    }
    ++liveTextures_;
    frameTextures_.push_back(out);
    return Result::Success();
}

Result VulkanTransientPool::EndFrame() {
    if (!frameActive_) return Result::Failure(ErrorCode::InvalidState);
    if (passActive_ != 0) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = device_->CaptureQueueWatermarks(wms);
    {
        std::lock_guard<std::mutex> stLock(device_->stateMutex_);
        for (auto th : frameTextures_) {
            for (auto it = device_->transientInitializedSubresources_.begin();
                 it != device_->transientInitializedSubresources_.end();) {
                if (it->resourceSlot == th.index) {
                    it = device_->transientInitializedSubresources_.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    for (auto th : frameTextures_) {
        (void)device_->textures_.MarkPendingDelete(th, device_->GetId(), wms, n, true);
    }
    for (auto bh : frameBuffers_) {
        (void)device_->buffers_.MarkPendingDelete(bh, device_->GetId(), wms, n, true);
    }
    for (auto& c : chunks_) {
        if (c.usedInCurrentFrame) {
            c.inFlightWatermarkCount = n;
            for (uint32_t i = 0; i < n && i < kMaxQueues; ++i) {
                c.inFlightWatermarks[i] = wms[i];
            }
            c.usedInCurrentFrame = false;
        }
        c.usedSets.clear();
    }
    reachability_.Reset();
    frameTextures_.clear();
    frameBuffers_.clear();
    frameActive_ = false;
    declaredPasses_ = 0;
    syncGraphDeclared_ = false;
    liveTextures_ = 0;
    liveBuffers_ = 0;
    return Result::Success();
}

void VulkanTransientPool::ForceFinalizeOnDestroy() {
    if (!frameActive_) return;
    passActive_ = 0;
    (void)EndFrame();
}

}  // namespace rhi::vulkan_backend
