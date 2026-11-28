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
VulkanQueue::VulkanQueue(VulkanDevice* device, QueueType type, uint32_t queueId,
                         uint32_t familyIndex, VkQueue queue, VkSemaphore timelineSem)
    : device_(device),
      type_(type),
      queueId_(queueId),
      familyIndex_(familyIndex),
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

    // 1. 收集 waitTokens（队列时间线 semaphore + SwapChain 二元 semaphore）
    std::vector<VkSemaphoreSubmitInfo> waitSems;
    for (const auto& tok : desc.waitTokens) {
        if (device_->IsIssuedQueueSubmitToken(tok)) {
            VulkanQueue* wq = device_->FindQueueById(tok.queueId);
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
            ssi.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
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

    // 3. 两阶段 IR Finalize 到真实 VkCommandBuffer + 批合并 vkCmdPipelineBarrier2
    std::lock_guard<std::mutex> stateLock(device_->stateMutex_);
    auto stagedStates = device_->globalStates_;
    std::vector<VkCommandBufferSubmitInfo> cmdInfos;
    VkSemaphore presentRenderFinishedSem = VK_NULL_HANDLE;
    uint64_t barrierCount = 0;
    uint64_t drawCount = 0;
    uint64_t dispatchCount = 0;

    FenceValue nextVal = fence_.GetLastSignaledValue() + 1;

    for (VulkanCommandList* cl : lists) {
        VkCommandBuffer cb = cl->GetVkCommandBuffer();
        const bool isAuto = cl->IsAutomaticBarriers();

        VkResult vr = dp.vkResetCommandBuffer(cb, 0);
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkResetCommandBuffer");

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vr = dp.vkBeginCommandBuffer(cb, &bi);
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkBeginCommandBuffer");

        std::vector<VkBufferMemoryBarrier2> pendingBufBarriers;
        std::vector<VkImageMemoryBarrier2> pendingImgBarriers;

        auto flushBatchedBarriers = [&]() {
            if (pendingBufBarriers.empty() && pendingImgBarriers.empty()) return;
            VkDependencyInfo di{};
            di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            di.bufferMemoryBarrierCount = static_cast<uint32_t>(pendingBufBarriers.size());
            di.pBufferMemoryBarriers = pendingBufBarriers.empty() ? nullptr : pendingBufBarriers.data();
            di.imageMemoryBarrierCount = static_cast<uint32_t>(pendingImgBarriers.size());
            di.pImageMemoryBarriers = pendingImgBarriers.empty() ? nullptr : pendingImgBarriers.data();
            dp.vkCmdPipelineBarrier2(cb, &di);
            barrierCount += pendingBufBarriers.size() + pendingImgBarriers.size();
            pendingBufBarriers.clear();
            pendingImgBarriers.clear();
        };

        auto queueBufferTransition = [&](Handle<Buffer> bh, ResourceState target, bool isWrite) {
            if (!isAuto) return;
            auto* b = device_->buffers_.Get(bh, device_->GetId());
            if (!b) return;
            VulkanDevice::StateKey key{0, bh.index, 0, 0, queueId_};
            auto it = stagedStates.find(key);
            ResourceState cur = (it != stagedStates.end()) ? it->second.state : ResourceState::Undefined;
            bool prevW = (it != stagedStates.end()) ? it->second.lastWasWrite : false;
            if (cur != target || prevW || isWrite) {
                auto srcM = ToVkStateMapping(cur);
                auto dstM = ToVkStateMapping(target);
                VkBufferMemoryBarrier2 bmb{};
                bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
                bmb.srcStageMask = srcM.stageMask;
                bmb.srcAccessMask = srcM.accessMask;
                bmb.dstStageMask = dstM.stageMask;
                bmb.dstAccessMask = dstM.accessMask;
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
            ResourceState cur = (it != stagedStates.end()) ? it->second.state : ResourceState::Undefined;
            bool prevW = (it != stagedStates.end()) ? it->second.lastWasWrite : false;
            if (cur != target || prevW || isWrite) {
                auto srcM = ToVkStateMapping(cur);
                auto dstM = ToVkStateMapping(target);
                VkImageMemoryBarrier2 imb{};
                imb.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                imb.srcStageMask = srcM.stageMask;
                imb.srcAccessMask = srcM.accessMask;
                imb.dstStageMask = dstM.stageMask;
                imb.dstAccessMask = dstM.accessMask;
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
                        queueBufferTransition(item.buffer, ResourceState::StorageRead, false);
                        break;
                    case BindingType::StorageBuffer:
                        queueBufferTransition(item.buffer, ResourceState::StorageReadWrite, true);
                        break;
                    case BindingType::SampledTexture:
                    case BindingType::CombinedTextureSampler:
                        if (auto* tv = device_->textureViews_.Get(item.textureView, device_->GetId())) {
                            queueImageTransition(tv->texture, tv->baseMip, tv->mipCount,
                                                 tv->baseArrayLayer, tv->arrayLayerCount,
                                                 tv->aspect, ResourceState::ShaderRead, false);
                        }
                        break;
                    case BindingType::StorageTexture:
                        if (auto* tv = device_->textureViews_.Get(item.textureView, device_->GetId())) {
                            queueImageTransition(tv->texture, tv->baseMip, tv->mipCount,
                                                 tv->baseArrayLayer, tv->arrayLayerCount,
                                                 tv->aspect, ResourceState::StorageReadWrite, true);
                        }
                        break;
                    default:
                        break;
                }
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
                    // 1.3 约定 7：Vulkan 负高度视口实现 Y 向下坐标系一致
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
                    dp.vkCmdSetStencilReference(cb, 3u, cmd.u32A);  // FRONT_AND_BACK
                    break;
                }
                case VkIrCommand::Type::SetBlendConstants: {
                    dp.vkCmdSetBlendConstants(cb, cmd.blendConstants);
                    break;
                }
                case VkIrCommand::Type::BeginRenderPass: {
                    // 预扫描当前 RenderPass 内部用到的缓冲区/纹理并提前在 vkCmdBeginRendering 之前批合并屏障
                    for (size_t look = cmdIdx + 1; look < cmds.size(); ++look) {
                        const auto& sub = cmds[look];
                        if (sub.type == VkIrCommand::Type::EndRenderPass) break;
                        if (sub.type == VkIrCommand::Type::SetVertexBuffer) {
                            queueBufferTransition(sub.bufA, ResourceState::VertexBuffer, false);
                        } else if (sub.type == VkIrCommand::Type::SetIndexBuffer) {
                            queueBufferTransition(sub.bufA, ResourceState::IndexBuffer, false);
                        } else if (sub.type == VkIrCommand::Type::DrawIndirect ||
                                   sub.type == VkIrCommand::Type::DrawIndexedIndirect) {
                            queueBufferTransition(sub.bufA, ResourceState::IndirectArgument, false);
                        } else if (sub.type == VkIrCommand::Type::SetBindingSet) {
                            queueBindingSetTransitions(sub.bindingSet);
                        }
                    }

                    std::vector<VkRenderingAttachmentInfo> colorAtts;
                    VkRenderingAttachmentInfo depthAtt{};
                    bool hasDepth = false;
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
                            if (auto* rtv = device_->textureViews_.Get(ca.resolveView, device_->GetId())) {
                                queueImageTransition(rtv->texture, rtv->baseMip, 1,
                                                     rtv->baseArrayLayer, rtv->arrayLayerCount,
                                                     rtv->aspect, ResourceState::RenderTarget, true);
                                rai.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
                                rai.resolveImageView = rtv->view;
                                rai.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            }
                        }
                        colorAtts.push_back(rai);
                    }
                    if (cmd.hasPassDepth) {
                        if (auto* tv = device_->textureViews_.Get(cmd.passDepth.view, device_->GetId())) {
                            auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
                            if (tex && ext.width == 0) {
                                ext = {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                                       std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)};
                            }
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
                            depthAtt.storeOp = ToVkStoreOp(cmd.passDepth.storeOp, cmd.passDepth.readOnly);
                            depthAtt.clearValue.depthStencil.depth = cmd.passDepth.clear.depth;
                            depthAtt.clearValue.depthStencil.stencil = cmd.passDepth.clear.stencil;
                            hasDepth = true;
                        }
                    }

                    // 在进入 Dynamic Rendering 前一次性发射本 Pass 合并后的全部屏障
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
                    ri.pColorAttachments = colorAtts.data();
                    if (hasDepth) ri.pDepthAttachment = &depthAtt;
                    dp.vkCmdBeginRendering(cb, &ri);
                    insideRendering = true;

                    // C-30: BeginRenderPass 自动重置视口和裁剪为当前 renderArea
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
                case VkIrCommand::Type::Dispatch: {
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
                                             dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ir);
                    }
                    break;
                }
                case VkIrCommand::Type::ClearRenderTarget: {
                    // 附录 A / Q-68: Vulkan Pass 外清屏使用空 Dynamic Rendering (LOAD_OP_CLEAR + STORE_OP_STORE)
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
                            ri.renderArea = {{0, 0},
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
                            ri.renderArea = {{0, 0},
                                             {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                                              std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)}};
                            ri.layerCount = tv->arrayLayerCount;
                            ri.pDepthAttachment = &dai;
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
                             bd.after == ResourceState::DepthReadWrite);
                        if (bd.buffer.IsValid()) {
                            if (auto* b = device_->buffers_.Get(bd.buffer, device_->GetId())) {
                                VkBufferMemoryBarrier2 bmb{};
                                bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
                                bmb.srcStageMask = srcM.stageMask;
                                bmb.srcAccessMask = srcM.accessMask;
                                bmb.dstStageMask = dstM.stageMask;
                                bmb.dstAccessMask = dstM.accessMask;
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
                                VkImageMemoryBarrier2 imb{};
                                imb.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                                imb.srcStageMask = srcM.stageMask;
                                imb.srcAccessMask = srcM.accessMask;
                                imb.dstStageMask = dstM.stageMask;
                                imb.dstAccessMask = dstM.accessMask;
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
                        }
                        ++endIdx;
                    }
                    if (!manualBufBarriers.empty() || !manualImgBarriers.empty()) {
                        VkDependencyInfo di{};
                        di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                        di.bufferMemoryBarrierCount =
                            static_cast<uint32_t>(manualBufBarriers.size());
                        di.pBufferMemoryBarriers =
                            manualBufBarriers.empty() ? nullptr : manualBufBarriers.data();
                        di.imageMemoryBarrierCount =
                            static_cast<uint32_t>(manualImgBarriers.size());
                        di.pImageMemoryBarriers =
                            manualImgBarriers.empty() ? nullptr : manualImgBarriers.data();
                        dp.vkCmdPipelineBarrier2(cb, &di);
                        barrierCount += manualBufBarriers.size() + manualImgBarriers.size();
                    }
                    cmdIdx = endIdx - 1;
                    break;
                }
            }
        }

        vr = dp.vkEndCommandBuffer(cb);
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkEndCommandBuffer");

        VkCommandBufferSubmitInfo cbsi{};
        cbsi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        cbsi.commandBuffer = cb;
        cmdInfos.push_back(cbsi);
    }

    // 4. 提交到真实 VkQueue（vkQueueSubmit2 + 信号 Timeline Semaphore）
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
        if (vr == VK_ERROR_DEVICE_LOST) {
            device_->SetFatalError(ErrorCode::DeviceLost, "vkQueueSubmit2 returned DEVICE_LOST");
        }
        return VkResultToRhi(vr, "vkQueueSubmit2");
    }

    device_->globalStates_ = std::move(stagedStates);
    if (auto* um = dynamic_cast<VulkanUploadManager*>(device_->GetUploadManager())) {
        um->RetireFlushedStaging();
    }
    for (VulkanCommandList* cl : lists) {
        cl->MarkSubmitted(this, signaledVal);
        for (VulkanCommandList* sec : cl->GetReferencedSecondaries()) {
            if (sec) sec->MarkSubmitted(this, signaledVal);
        }
    }
    if (device_->statsEnabled_) {
        device_->statBarriers_.fetch_add(barrierCount, std::memory_order_relaxed);
        device_->statDrawCalls_.fetch_add(drawCount, std::memory_order_relaxed);
        device_->statDispatchCalls_.fetch_add(dispatchCount, std::memory_order_relaxed);
    }
    SubmissionToken tok{device_->GetId(), queueId_, signaledVal};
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
    if (cmdPool_ && device_ && device_->GetVkDevice()) {
        device_->Dp().vkDestroyCommandPool(device_->GetVkDevice(), cmdPool_, nullptr);
        cmdPool_ = VK_NULL_HANDLE;
        cmdBuf_ = VK_NULL_HANDLE;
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
    state_ = CommandListState::Initial;
    submittedQueue_ = nullptr;
    submittedValue_ = 0;
    inRenderPass_ = false;
    hasError_ = false;
    lastError_.clear();
    commands_.clear();
    referencedSecondaries_.clear();
    return Result::Success();
}

void VulkanCommandList::SetPipeline(Handle<Pipeline> h) {
    if (!EnsureRecording("SetPipeline")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetPipeline;
    c.pipeline = h;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::SetBindingSet(uint32_t slot, Handle<BindingSet> h) {
    if (!EnsureRecording("SetBindingSet")) return;
    VkIrCommand c{};
    c.type = VkIrCommand::Type::SetBindingSet;
    c.u32A = slot;
    c.bindingSet = h;
    commands_.push_back(std::move(c));
}
void VulkanCommandList::SetBindlessHeap(uint32_t, uint32_t, Handle<BindlessHeap>) {
    ReportError("validation", "Bindless unsupported on current Vulkan Caps");
}
void VulkanCommandList::SetPushConstants(uint32_t offset, std::span<const std::byte> data) {
    if (!EnsureRecording("SetPushConstants")) return;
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
    if (inRenderPass_) {
        ReportError("validation", "Nested BeginRenderPass");
        return;
    }
    currentPassColorFormats_.clear();
    currentPassDepthFormat_ = Format::Undefined;
    currentPassSampleCount_ = 1;
    currentPassDepthReadOnly_ = false;
    Extent2D ext{0, 0};
    for (const auto& ca : desc.colorAttachments) {
        if (auto* tv = device_->textureViews_.Get(ca.view, device_->GetId())) {
            currentPassColorFormats_.push_back(tv->format);
            if (auto* tex = device_->textures_.Get(tv->texture, device_->GetId())) {
                currentPassSampleCount_ = tex->info.sampleCount;
                if (ext.width == 0) {
                    ext = {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                           std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)};
                }
            }
        }
    }
    if (desc.hasDepthStencil) {
        if (auto* tv = device_->textureViews_.Get(desc.depthStencil.view, device_->GetId())) {
            currentPassDepthFormat_ = tv->format;
            currentPassDepthReadOnly_ = desc.depthStencil.readOnly;
            if (auto* tex = device_->textures_.Get(tv->texture, device_->GetId())) {
                currentPassSampleCount_ = tex->info.sampleCount;
                if (ext.width == 0) {
                    ext = {std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
                           std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip)};
                }
            }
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
void VulkanCommandList::DispatchMesh(uint32_t, uint32_t, uint32_t) {
    ReportError("validation", "Mesh shader unsupported on current Vulkan Caps");
}
void VulkanCommandList::DispatchMeshIndirect(Handle<Buffer>, uint64_t) {
    ReportError("validation", "Mesh shader unsupported on current Vulkan Caps");
}
void VulkanCommandList::SetRayTracingPipeline(Handle<RayTracingPipeline>) {
    ReportError("validation", "RayTracing unsupported on current Vulkan Caps");
}
void VulkanCommandList::BuildAccelerationStructure(const AccelerationStructureBuildDesc&) {
    ReportError("validation", "RayTracing unsupported on current Vulkan Caps");
}
void VulkanCommandList::CopyAccelerationStructure(Handle<AccelerationStructure>,
                                                  Handle<AccelerationStructure>,
                                                  AccelerationStructureCopyMode) {
    ReportError("validation", "RayTracing unsupported on current Vulkan Caps");
}
void VulkanCommandList::DispatchRays(const DispatchRaysDesc&) {
    ReportError("validation", "RayTracing unsupported on current Vulkan Caps");
}
void VulkanCommandList::DispatchRaysIndirect(const DispatchRaysIndirectDesc&) {
    ReportError("validation", "RayTracing unsupported on current Vulkan Caps");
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
void VulkanCommandList::BeginDebugLabel(const char*) {}
void VulkanCommandList::EndDebugLabel() {}

// ============================================================================
// VulkanUploadManager / VulkanReadbackManager
// ============================================================================
VulkanUploadManager::~VulkanUploadManager() = default;

void VulkanUploadManager::DestroyPendingStaging() {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.clear();
    flushedStaging_.clear();
    pendingBytes_.store(0, std::memory_order_release);
}

void VulkanUploadManager::RetireFlushedStaging() {
    std::vector<Handle<Buffer>> toDestroy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        toDestroy.swap(flushedStaging_);
    }
    for (auto h : toDestroy) {
        (void)device_->Destroy(h);
    }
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
        // stagingBuf 走延迟销毁水位：将在本次 Submit 完成后由 CollectGarbage 回收！
        // 注：在 Submit 之前标记 PendingDelete 需捕获至少本次提交后的水位，
        // 为避免提前释放，先保留至下次 CollectGarbage 或显式挂接在提交完成前；
        // 这里直接交给 Device::Destroy 前由调用方提交即可安全回收。
        {
            std::lock_guard<std::mutex> lock(mutex_);
            flushedStaging_.push_back(op.stagingBuf);
        }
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
    auto* tex = device_->textures_.Get(desc.texture, device_->GetId());
    if (!buf || !tex || buf->info.memory != MemoryType::Readback ||
        !Has(tex->info.usage, TextureUsage::CopySrc)) {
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

void VulkanTransientPool::BeginFrame(uint64_t) {
    frameActive_ = true;
    declaredPasses_ = 0;
    passActive_ = 0;
    nextPass_ = 1;
    liveTextures_ = 0;
    liveBuffers_ = 0;
    for (auto& c : chunks_) c.intervals.clear();
}

Result VulkanTransientPool::DeclarePasses(uint32_t passCount) {
    if (!frameActive_ || declaredPasses_ != 0) return Result::Failure(ErrorCode::InvalidState);
    if (passCount == 0) return Result::Failure(ErrorCode::InvalidArgument);
    declaredPasses_ = passCount;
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
    if (d.firstUse < 1 || d.lastUse < d.firstUse || d.lastUse > declaredPasses_ ||
        d.desc.size == 0 || d.desc.memory != MemoryType::GpuOnly ||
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

    // 寻找无区间重叠且兼容 memoryType 的已有 VkDeviceMemory 别名块
    MemoryChunk* chosen = nullptr;
    bool aliased = false;
    for (auto& c : chunks_) {
        if (c.memoryTypeIndex != memIdx || c.sizeBytes < req.size) continue;
        bool overlap = false;
        for (const auto& [a, b] : c.intervals) {
            if (!(d.lastUse < a || d.firstUse > b)) {
                overlap = true;
                break;
            }
        }
        if (!overlap) {
            chosen = &c;
            aliased = !c.intervals.empty();
            break;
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
        chunks_.push_back({mem, req.size, memIdx, {}});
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
    chosen->intervals.emplace_back(d.firstUse, d.lastUse);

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
    if (d.firstUse < 1 || d.lastUse < d.firstUse || d.lastUse > declaredPasses_ ||
        d.desc.memory != MemoryType::GpuOnly || d.desc.sharing != SharingMode::Exclusive ||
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
        bool overlap = false;
        for (const auto& [a, b] : c.intervals) {
            if (!(d.lastUse < a || d.firstUse > b)) {
                overlap = true;
                break;
            }
        }
        if (!overlap) {
            chosen = &c;
            aliased = !c.intervals.empty();
            break;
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
        chunks_.push_back({mem, req.size, memIdx, {}});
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
    chosen->intervals.emplace_back(d.firstUse, d.lastUse);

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
    ++liveTextures_;
    frameTextures_.push_back(out);
    return Result::Success();
}

Result VulkanTransientPool::EndFrame() {
    if (!frameActive_) return Result::Failure(ErrorCode::InvalidState);
    if (passActive_ != 0) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = device_->CaptureQueueWatermarks(wms);
    for (auto th : frameTextures_) {
        (void)device_->textures_.MarkPendingDelete(th, device_->GetId(), wms, n, true);
    }
    for (auto bh : frameBuffers_) {
        (void)device_->buffers_.MarkPendingDelete(bh, device_->GetId(), wms, n, true);
    }
    frameTextures_.clear();
    frameBuffers_.clear();
    frameActive_ = false;
    declaredPasses_ = 0;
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
