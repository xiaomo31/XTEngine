#include "null_internal.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace rhi::null_backend {

// ============================================================================
// NullFence
// ============================================================================
Result NullFence::Wait(FenceValue value, uint64_t timeoutNs) {
    if (completed_.load(std::memory_order_acquire) >= value) {
        return Result::Success();
    }
    if (timeoutNs == 0) {
        return Result::Failure(ErrorCode::Timeout, "Fence wait timed out (non-blocking)");
    }
    std::unique_lock<std::mutex> lock(mutex_);
    if (timeoutNs == UINT64_MAX) {
        cv_.wait(lock, [&] { return completed_.load(std::memory_order_acquire) >= value; });
        return Result::Success();
    }
    auto dur = std::chrono::nanoseconds(timeoutNs);
    bool ok = cv_.wait_for(lock, dur, [&] {
        return completed_.load(std::memory_order_acquire) >= value;
    });
    return ok ? Result::Success() : Result::Failure(ErrorCode::Timeout, "Fence wait timed out");
}

void NullFence::SetCompleted(FenceValue v) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        FenceValue cur = completed_.load(std::memory_order_acquire);
        if (v > cur) {
            completed_.store(v, std::memory_order_release);
        }
    }
    cv_.notify_all();
}

// ============================================================================
// NullQueue
// ============================================================================
NullQueue::NullQueue(NullDevice* device, QueueType type, uint32_t queueId)
    : device_(device), type_(type), queueId_(queueId) {}

Result NullQueue::WaitIdle() {
    if (device_->IsShutdown()) {
        return Result::Failure(ErrorCode::InvalidState, "Device shut down");
    }
    fence_.SetCompleted(fence_.GetLastSignaledValue());
    return Result::Success();
}

static bool HasSatisfyingWaitToken(std::span<const SubmissionToken> waitTokens,
                                   const NullQueue* targetQueue, FenceValue needValue) {
    if (!targetQueue) return false;
    for (const auto& t : waitTokens) {
        if (t.queueId == targetQueue->GetQueueId() && t.value >= needValue) {
            return true;
        }
    }
    return false;
}

Result NullQueue::Submit(const SubmitDesc& desc, SubmissionToken* out) {
    if (out) *out = {};
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;

    std::lock_guard<std::mutex> submitLock(submitMutex_);

    // 1. 校验 waitTokens（4.4 & 4.9 & C-32）
    std::vector<SubmissionToken> scTokensToConsume;
    for (const auto& tok : desc.waitTokens) {
        if (device_->IsIssuedQueueSubmitToken(tok)) {
            NullQueue* wq = device_->FindQueueById(tok.queueId);
            if (wq == this && tok.value > fence_.GetLastSignaledValue()) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "Self-dependency waitToken on future value");
            }
        } else if (device_->IsSwapChainImageReadyToken(tok)) {
            if (device_->IsSwapChainTokenConsumed(tok)) {
                return Result::Failure(ErrorCode::InvalidState,
                                       "SwapChain imageReady token already consumed");
            }
            // 同批重复传同一 imageReady 也拒绝
            for (const auto& prev : scTokensToConsume) {
                if (prev == tok) {
                    return Result::Failure(ErrorCode::InvalidState,
                                           "Duplicate SwapChain imageReady token in Submit");
                }
            }
            scTokensToConsume.push_back(tok);
        } else {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Unrecognized or unissued waitToken");
        }
    }

    // 2. 校验 CommandList 状态、队列类型、自动/手动屏障混用（C-15）
    std::vector<NullCommandList*> lists;
    lists.reserve(desc.commandLists.size());
    std::optional<bool> batchAutoMode;
    for (CommandList* raw : desc.commandLists) {
        if (!raw) {
            return Result::Failure(ErrorCode::InvalidArgument, "Null CommandList in SubmitDesc");
        }
        auto* cl = dynamic_cast<NullCommandList*>(raw);
        if (!cl) return Result::Failure(ErrorCode::InvalidArgument, "Foreign CommandList");
        if (cl->GetLevel() != CommandListLevel::Primary) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Secondary CommandList cannot be submitted directly to Queue");
        }
        if (cl->GetState() == CommandListState::Submitted) {
            return Result::Failure(ErrorCode::AlreadyInUse, "CommandList already Submitted");
        }
        if (cl->GetState() != CommandListState::Executable) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "CommandList must be in Executable state to Submit");
        }
        if (cl->GetQueueType() != type_) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "CommandList queueType mismatch with Queue");
        }
        if (cl->HasRecordingError()) {
            return Result::Failure(ErrorCode::ValidationFailed, cl->LastRecordingError());
        }
        if (!batchAutoMode.has_value()) {
            batchAutoMode = cl->IsAutomaticBarriers();
        } else if (*batchAutoMode != cl->IsAutomaticBarriers()) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Cannot mix automatic and manual barrier CommandLists in one Submit");
        }
        lists.push_back(cl);
    }

    // 3. 预分配提交水位，并在副本上做两阶段状态解析 + AS 水位预演（保证 C-47 失败原子回滚）
    FenceValue prevSignaled = fence_.GetLastSignaledValue();
    FenceValue newValue = prevSignaled + 1;
    SubmissionToken newToken{device_->GetId(), queueId_, newValue};

    // 拷贝全局状态快照以便失败时完整回滚
    std::lock_guard<std::mutex> stateLock(device_->stateMutex_);
    auto stagedStates = device_->globalStates_;
    auto stagedTransientInit = device_->transientInitializedSubresources_;
    auto stagedPendingBlas = device_->pendingBlasWritesPerQueue_[queueId_ % kMaxQueues];
    std::vector<EmittedBarrier> emittedBarriers;

    struct AsRollbackEntry {
        Handle<AccelerationStructure> h;
        NullQueue* prevInitQ = nullptr;
        FenceValue prevInitV = 0;
        NullQueue* prevLastQ = nullptr;
        FenceValue prevLastV = 0;
        uint32_t prevBuiltInstances = 0;
        bool prevClonedNoInput = false;
        std::vector<NullAccelerationStructureObj::GeomSignature> prevGeomSigs;
    };
    std::vector<AsRollbackEntry> asRollbacks;
    auto saveAsForRollback = [&](Handle<AccelerationStructure> h,
                                 const NullAccelerationStructureObj& a) {
        for (const auto& e : asRollbacks) {
            if (e.h == h) return;
        }
        asRollbacks.push_back(AsRollbackEntry{h, a.initialBuildQueue, a.initialBuildValue,
                                              a.lastWriteQueue, a.lastWriteValue,
                                              a.builtInstanceCount, a.clonedWithoutInputBuffers,
                                              a.geomSigs});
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
            }
        }
    };

    // 解析每条 CommandList 的 UsageEvents（5.2 两阶段模型）
    uint64_t totalDraws = 0;
    uint64_t totalDispatches = 0;
    for (NullCommandList* cl : lists) {
        const bool isAuto = cl->IsAutomaticBarriers();
        std::set<std::pair<UsageEvent::Kind, uint32_t>> aliasBarrierEmitted;

        for (const UsageEvent& ev : cl->GetUsageEvents()) {
            // 瞬态纹理首次使用禁止 LoadOp::Load（C-37）：在提交顺序中精确核验前序通道是否已初始化
            if (!ev.isManualBarrier && ev.kind == UsageEvent::Kind::Texture) {
                if (ev.isTransientLoadOpLoad) {
                    NullDevice::TransientSubresourceKey tk{
                        ev.resourceSlot,
                        ev.range.baseMip,
                        ev.range.baseArrayLayer,
                    };
                    if (stagedTransientInit.count(tk) == 0) {
                        rollbackAs();
                        const char* msg =
                            "Transient aliased resource forbids LoadOp::Load on initial use (C-37)";
                        device_->GetDebugLayer()->ReportMessage(Severity::Error, "validation", msg);
                        return Result::Failure(ErrorCode::ValidationFailed, msg);
                    }
                }
                if (ev.isWrite || (ev.isTransientTexture && !ev.isTransientLoadOpLoad)) {
                    const uint32_t mipCnt = std::max<uint32_t>(1u, ev.range.mipCount);
                    const uint32_t layerCnt = std::max<uint32_t>(1u, ev.range.arrayLayerCount);
                    for (uint32_t m = 0; m < mipCnt; ++m) {
                        for (uint32_t l = 0; l < layerCnt; ++l) {
                            stagedTransientInit.insert(NullDevice::TransientSubresourceKey{
                                ev.resourceSlot,
                                ev.range.baseMip + m,
                                ev.range.baseArrayLayer + l,
                            });
                        }
                    }
                }
            }

            // 瞬态池手动模式纯别名内存屏障（4.15 契约 8 & Q-145）
            if (!isAuto && ev.isTransientAliased) {
                auto aliasKey = std::make_pair(ev.kind, ev.resourceSlot);
                if (aliasBarrierEmitted.insert(aliasKey).second) {
                    EmittedBarrier ab{};
                    ab.kind = (ev.kind == UsageEvent::Kind::Buffer)
                                  ? EmittedBarrier::ResourceKind::Buffer
                                  : EmittedBarrier::ResourceKind::Texture;
                    ab.resourceSlot = ev.resourceSlot;
                    ab.isAliasingBarrier = true;
                    emittedBarriers.push_back(ab);
                }
            }

            // 全局 AS 屏障（5.20 & Q-80）
            if (ev.isGlobalAsSync && isAuto) {
                if (!stagedPendingBlas.empty()) {
                    EmittedBarrier gb{};
                    gb.kind = EmittedBarrier::ResourceKind::GlobalAs;
                    gb.before = ResourceState::AccelerationStructureWrite;
                    gb.after = ResourceState::AccelerationStructureRead;
                    emittedBarriers.push_back(gb);
                    for (uint32_t blasSlot : stagedPendingBlas) {
                        NullDevice::StateKey bk{UsageEvent::Kind::AccelerationStructure, blasSlot, 0,
                                                0, queueId_};
                        stagedStates[bk] = {ResourceState::AccelerationStructureRead, false};
                    }
                    stagedPendingBlas.clear();
                }
                continue;
            }

            if (ev.isManualBarrier) {
                // 手动屏障在自动模式下也保留并同步更新全局状态表（4.3 & 5.2）
                NullDevice::StateKey key{ev.kind, ev.resourceSlot, ev.range.baseMip,
                                         ev.range.baseArrayLayer, queueId_};
                EmittedBarrier mb{};
                mb.kind = (ev.kind == UsageEvent::Kind::Buffer)
                              ? EmittedBarrier::ResourceKind::Buffer
                              : (ev.kind == UsageEvent::Kind::Texture
                                     ? EmittedBarrier::ResourceKind::Texture
                                     : EmittedBarrier::ResourceKind::AccelerationStructure);
                mb.resourceSlot = ev.resourceSlot;
                mb.mip = ev.range.baseMip;
                mb.arrayLayer = ev.range.baseArrayLayer;
                mb.before = ev.manualBefore;
                mb.after = ev.requiredState;
                mb.isManual = true;
                emittedBarriers.push_back(mb);
                stagedStates[key] = {ev.requiredState, ev.isWrite};
                continue;
            }

            if (!isAuto) {
                // 手动模式不得插入任何自动屏障（C-04）
                continue;
            }

            // 自动屏障解析（5.2 & C-48）
            NullDevice::StateKey key{ev.kind, ev.resourceSlot, ev.range.baseMip,
                                     ev.range.baseArrayLayer, queueId_};
            auto it = stagedStates.find(key);
            ResourceState curState = ResourceState::Undefined;
            bool lastWasWrite = false;
            if (it != stagedStates.end()) {
                curState = it->second.state;
                lastWasWrite = it->second.lastWasWrite;
            }

            if (curState != ev.requiredState) {
                EmittedBarrier b{};
                b.kind = (ev.kind == UsageEvent::Kind::Buffer)
                             ? EmittedBarrier::ResourceKind::Buffer
                             : (ev.kind == UsageEvent::Kind::Texture
                                    ? EmittedBarrier::ResourceKind::Texture
                                    : EmittedBarrier::ResourceKind::AccelerationStructure);
                b.resourceSlot = ev.resourceSlot;
                b.mip = ev.range.baseMip;
                b.arrayLayer = ev.range.baseArrayLayer;
                b.before = curState;
                b.after = ev.requiredState;
                b.isAliasingBarrier = ev.isTransientAliased &&
                                      aliasBarrierEmitted.insert({ev.kind, ev.resourceSlot}).second;
                emittedBarriers.push_back(b);
            } else if ((lastWasWrite || ev.isWrite) && !ev.isRenderPassAttachment) {
                // 同状态写后写 / 跨 Pass 写-读必须发射执行/内存/UAV 屏障（C-48 & Q-74）
                EmittedBarrier b{};
                b.kind = (ev.kind == UsageEvent::Kind::Buffer)
                             ? EmittedBarrier::ResourceKind::Buffer
                             : (ev.kind == UsageEvent::Kind::Texture
                                    ? EmittedBarrier::ResourceKind::Texture
                                    : EmittedBarrier::ResourceKind::AccelerationStructure);
                b.resourceSlot = ev.resourceSlot;
                b.mip = ev.range.baseMip;
                b.arrayLayer = ev.range.baseArrayLayer;
                b.before = curState;
                b.after = ev.requiredState;
                b.isExecutionOrUavBarrier = true;
                emittedBarriers.push_back(b);
            }

            stagedStates[key] = {ev.requiredState, ev.isWrite};
            if (ev.kind == UsageEvent::Kind::AccelerationStructure &&
                ev.requiredState == ResourceState::AccelerationStructureWrite) {
                stagedPendingBlas.insert(ev.resourceSlot);
            }
        }

        // 检查 AS 前置构建依赖（5.18 CanReferenceOnGpu）并预演水位更新
        for (const IrCommand& cmd : cl->GetCommands()) {
            if (cmd.type == IrCommand::Type::BuildAccelerationStructure) {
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
                    dst->initialBuildValue = newValue;
                }
                dst->lastWriteQueue = this;
                dst->lastWriteValue = newValue;
                dst->clonedWithoutInputBuffers = false;
                if (dst->type == AccelerationStructureType::TopLevel && cmd.u32A > 0) {
                    dst->builtInstanceCount = cmd.u32A;
                }
                if (dst->type == AccelerationStructureType::BottomLevel &&
                    !cmd.asGeometries.empty()) {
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
            } else if (cmd.type == IrCommand::Type::CopyAccelerationStructure) {
                auto* dst = device_->accelStructs_.Get(cmd.asDst, device_->GetId());
                auto* src = device_->accelStructs_.Get(cmd.asSrc, device_->GetId());
                if (!dst || !src) {
                    rollbackAs();
                    return Result::Failure(ErrorCode::StaleHandle, "AS handle stale in CopyAS");
                }
                bool srcReady = (src->lastWriteQueue != nullptr && src->lastWriteValue != 0) &&
                                (src->lastWriteQueue == this ||
                                 src->lastWriteQueue->GetCompletedValue() >= src->lastWriteValue ||
                                 HasSatisfyingWaitToken(desc.waitTokens, src->lastWriteQueue,
                                                        src->lastWriteValue));
                if (!srcReady) {
                    rollbackAs();
                    return Result::Failure(ErrorCode::ValidationFailed,
                                           "CopyAccelerationStructure src AS not built or missing waitToken");
                }
                saveAsForRollback(cmd.asDst, *dst);
                if (cmd.asCopyMode == AccelerationStructureCopyMode::Clone) {
                    dst->geomSigs = src->geomSigs;
                    dst->builtInstanceCount = src->builtInstanceCount;
                    dst->clonedWithoutInputBuffers = true;
                } else if (cmd.asCopyMode == AccelerationStructureCopyMode::Compact) {
                    dst->sizeBytes = src->compactedSizeBytes;
                }
                if (dst->initialBuildQueue == nullptr) {
                    dst->initialBuildQueue = this;
                    dst->initialBuildValue = newValue;
                }
                dst->lastWriteQueue = this;
                dst->lastWriteValue = newValue;
            } else if (cmd.type == IrCommand::Type::DispatchRays ||
                       cmd.type == IrCommand::Type::DispatchRaysIndirect) {
                if (auto* sbt = device_->sbts_.Get(cmd.sbt, device_->GetId())) {
                    sbt->everSubmitted = true;
                }
            } else if (cmd.type == IrCommand::Type::SetBindingSet) {
                // 检查 BindingSet 中引用的 TLAS 是否已有前置构建与跨队列依赖
                // （cmd.u32B 存 BindingSet index 供快速查验）
                Handle<BindingSet> bsh{cmd.u32B, cmd.u32C, device_->GetId()};
                if (auto* bs = device_->bindingSets_.Get(bsh, device_->GetId())) {
                    for (const auto& item : bs->items) {
                        if (item.accelerationStructure.IsValid()) {
                            auto* asObj = device_->accelStructs_.Get(item.accelerationStructure,
                                                                     device_->GetId());
                            if (!asObj) {
                                rollbackAs();
                                return Result::Failure(ErrorCode::StaleHandle,
                                                       "TLAS in BindingSet is stale");
                            }
                            bool okRef = (asObj->lastWriteQueue != nullptr &&
                                          asObj->lastWriteValue != 0) &&
                                         (asObj->lastWriteQueue == this ||
                                          asObj->lastWriteQueue->GetCompletedValue() >=
                                              asObj->lastWriteValue ||
                                          HasSatisfyingWaitToken(desc.waitTokens,
                                                                 asObj->lastWriteQueue,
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
        totalDraws += cl->GetRecordedDraws();
        totalDispatches += cl->GetRecordedDispatches();
    }

    // 4. 注入的提交失败测试（C-47 / T-32 回滚验证）
    if (device_->ConsumeInjectNextSubmitFail()) {
        rollbackAs();
        return Result::Failure(ErrorCode::ValidationFailed,
                               "Injected submit validation failure (state rolled back)");
    }

    // 5. 提交生效：消耗 SwapChain imageReady 凭据、提交全局状态表、推进时间线、模拟执行内存拷贝/查询
    for (const auto& scTok : scTokensToConsume) {
        device_->TryConsumeSwapChainToken(scTok);
    }
    device_->globalStates_ = std::move(stagedStates);
    device_->transientInitializedSubresources_ = std::move(stagedTransientInit);
    device_->pendingBlasWritesPerQueue_[queueId_ % kMaxQueues] = std::move(stagedPendingBlas);
    device_->lastSubmitBarriers_ = emittedBarriers;

    FenceValue signaledVal = fence_.AdvanceSignaled();
    newToken.value = signaledVal;

    // 模拟执行 IR 中的数据拷贝、清零、查询
    for (NullCommandList* cl : lists) {
        for (const auto& heapHandle : cl->GetReferencedBindlessHeaps()) {
            if (auto* heap = device_->bindlessHeaps_.Get(heapHandle, device_->GetId())) {
                heap->RecordInFlightUse(newToken);
            }
        }
        for (const IrCommand& cmd : cl->GetCommands()) {
            switch (cmd.type) {
                case IrCommand::Type::UploadBufferCopy: {
                    if (auto* dst = device_->buffers_.Get(cmd.bufA, device_->GetId())) {
                        if (cmd.offsetA + cmd.payload.size() <= dst->data.size()) {
                            std::memcpy(dst->data.data() + cmd.offsetA, cmd.payload.data(),
                                        cmd.payload.size());
                        }
                        dst->hasPendingUnflushedUpload = false;
                        dst->uploadReadyValue = signaledVal;
                    }
                    break;
                }
                case IrCommand::Type::UploadTextureCopy: {
                    if (auto* dst = device_->textures_.Get(cmd.texA, device_->GetId())) {
                        size_t n = std::min(dst->data.size(), cmd.payload.size());
                        if (n > 0) std::memcpy(dst->data.data(), cmd.payload.data(), n);
                        dst->hasPendingUnflushedUpload = false;
                    }
                    break;
                }
                case IrCommand::Type::CopyBuffer: {
                    auto* dst = device_->buffers_.Get(cmd.bufA, device_->GetId());
                    auto* src = device_->buffers_.Get(cmd.bufB, device_->GetId());
                    if (dst && src && cmd.offsetA + cmd.size <= dst->data.size() &&
                        cmd.offsetB + cmd.size <= src->data.size()) {
                        std::memcpy(dst->data.data() + cmd.offsetA, src->data.data() + cmd.offsetB,
                                    static_cast<size_t>(cmd.size));
                    }
                    break;
                }
                case IrCommand::Type::ClearBuffer: {
                    auto* dst = device_->buffers_.Get(cmd.bufA, device_->GetId());
                    if (dst && cmd.offsetA + cmd.size <= dst->data.size()) {
                        uint32_t fillVal = cmd.u32A;
                        for (uint64_t p = 0; p + 4 <= cmd.size; p += 4) {
                            std::memcpy(dst->data.data() + cmd.offsetA + p, &fillVal, 4);
                        }
                    }
                    break;
                }
                case IrCommand::Type::CopyTextureToBuffer: {
                    auto* dst = device_->buffers_.Get(cmd.copyBufTex.buffer, device_->GetId());
                    auto* src = device_->textures_.Get(cmd.copyBufTex.texture, device_->GetId());
                    if (dst && src) {
                        FormatInfo fi = GetStaticFormatInfo(src->info.format, cmd.copyBufTex.aspect);
                        uint32_t bpb = fi.bytesPerBlock > 0 ? fi.bytesPerBlock : 4;
                        uint32_t bx = (cmd.copyBufTex.extent.width + fi.blockExtent.width - 1) /
                                      fi.blockExtent.width;
                        uint32_t by = (cmd.copyBufTex.extent.height + fi.blockExtent.height - 1) /
                                      fi.blockExtent.height;
                        uint32_t tightRow = bx * bpb;
                        uint64_t rowPitch = cmd.copyBufTex.rowPitch > 0 ? cmd.copyBufTex.rowPitch
                                                                        : tightRow;
                        uint32_t totalRows = by * std::max<uint32_t>(1, cmd.copyBufTex.extent.depth);
                        for (uint32_t rIdx = 0; rIdx < totalRows; ++rIdx) {
                            uint64_t srcOff = static_cast<uint64_t>(rIdx) * tightRow;
                            uint64_t dstOff = cmd.copyBufTex.bufferOffset + rIdx * rowPitch;
                            if (srcOff + tightRow <= src->data.size() &&
                                dstOff + tightRow <= dst->data.size()) {
                                std::memcpy(dst->data.data() + dstOff, src->data.data() + srcOff,
                                            tightRow);
                            }
                        }
                    }
                    break;
                }
                case IrCommand::Type::ResetQueryPool: {
                    if (auto* qp = device_->queryPools_.Get(cmd.queryPool, device_->GetId())) {
                        for (uint32_t i = cmd.u32A; i < cmd.u32A + cmd.u32B && i < qp->count; ++i) {
                            qp->resetFlags[i] = true;
                            qp->results[i] = QueryResult{};
                        }
                    }
                    break;
                }
                case IrCommand::Type::WriteTimestamp: {
                    if (auto* qp = device_->queryPools_.Get(cmd.queryPool, device_->GetId())) {
                        if (cmd.u32A < qp->count) {
                            qp->results[cmd.u32A].value = signaledVal * 1000ull + cmd.ordinal;
                            qp->results[cmd.u32A].available = true;
                            qp->lastWriteQueue = this;
                            qp->lastWriteValue = signaledVal;
                        }
                    }
                    break;
                }
                case IrCommand::Type::EndQuery: {
                    if (auto* qp = device_->queryPools_.Get(cmd.queryPool, device_->GetId())) {
                        if (cmd.u32A < qp->count) {
                            if (qp->type == QueryType::Occlusion) {
                                qp->results[cmd.u32A].value = 1024;
                            } else if (qp->type == QueryType::PipelineStatistics) {
                                auto& ps = qp->results[cmd.u32A].pipelineStats;
                                if (Has(qp->statistics, PipelineStatisticFlags::InputAssemblyVertices))
                                    ps.inputAssemblyVertices = 3;
                                if (Has(qp->statistics, PipelineStatisticFlags::InputAssemblyPrimitives))
                                    ps.inputAssemblyPrimitives = 1;
                                if (Has(qp->statistics, PipelineStatisticFlags::VertexShaderInvocations))
                                    ps.vertexShaderInvocations = 3;
                                if (Has(qp->statistics, PipelineStatisticFlags::FragmentShaderInvocations))
                                    ps.fragmentShaderInvocations = 64;
                                if (Has(qp->statistics, PipelineStatisticFlags::ComputeShaderInvocations))
                                    ps.computeShaderInvocations = 64;
                            }
                            qp->results[cmd.u32A].available = true;
                            qp->lastWriteQueue = this;
                            qp->lastWriteValue = signaledVal;
                        }
                    }
                    break;
                }
                default:
                    break;
            }
        }
        cl->MarkSubmitted(this, signaledVal);
        for (NullCommandList* sec : cl->GetReferencedSecondaries()) {
            if (sec) sec->MarkSubmitted(this, signaledVal);
        }
    }

    if (device_->statsEnabled_) {
        device_->statBarriers_.fetch_add(emittedBarriers.size(), std::memory_order_relaxed);
        device_->statDrawCalls_.fetch_add(totalDraws, std::memory_order_relaxed);
        device_->statDispatchCalls_.fetch_add(totalDispatches, std::memory_order_relaxed);
    }

    if (device_->IsAutoComplete()) {
        fence_.SetCompleted(signaledVal);
    }

    if (out) *out = newToken;
    return Result::Success();
}

}  // namespace rhi::null_backend
