#include "null_internal.h"

#include <algorithm>
#include <cstring>

namespace rhi::null_backend {

NullCommandList::NullCommandList(NullDevice* device, const CommandListDesc& desc, bool autoBarriers)
    : device_(device),
      queueType_(desc.queueType),
      level_(desc.level),
      autoBarriers_(autoBarriers),
      enableDebugLabels_(desc.enableDebugLabels) {
    if (desc.debugName) debugName_ = desc.debugName;
    if (desc.level == CommandListLevel::Secondary && desc.inheritance) {
        inheritedColorFormats_.assign(desc.inheritance->colorFormats.begin(),
                                      desc.inheritance->colorFormats.end());
        inheritedDepthFormat_ = desc.inheritance->depthStencilFormat;
        inheritedSampleCount_ = desc.inheritance->sampleCount;
        inheritedDepthReadOnly_ = desc.inheritance->depthReadOnly;
        inheritedRenderArea_ = desc.inheritance->renderArea;
    }
}

bool NullCommandList::EnsureRecording(const char* op) {
    if (state_ != CommandListState::Recording &&
        state_ != CommandListState::InsideRenderPass) {
        ReportValidation("validation", std::string(op) + " called outside Recording state");
        return false;
    }
    return true;
}

void NullCommandList::ReportValidation(const char* category, const std::string& msg) {
    hasValidationError_ = true;
    if (lastValidationError_.empty()) lastValidationError_ = msg;
    device_->GetDebugLayer()->ReportMessage(Severity::Error, category, msg.c_str());
}

void NullCommandList::RecordUsage(UsageEvent ev) {
    ev.commandOrdinal = nextOrdinal_;
    usageEvents_.push_back(ev);
}

Result NullCommandList::Begin() {
    if (state_ == CommandListState::Invalid) {
        return Result::Failure(ErrorCode::InvalidState, "CommandList is Invalid");
    }
    if (state_ == CommandListState::Submitted) {
        return Result::Failure(ErrorCode::AlreadyInUse, "CommandList is still Submitted");
    }
    if (state_ != CommandListState::Initial) {
        return Result::Failure(ErrorCode::InvalidState, "Begin requires Initial state");
    }
    hasValidationError_ = false;
    lastValidationError_.clear();
    commands_.clear();
    usageEvents_.clear();
    referencedBindlessHeaps_.clear();
    referencedSecondaries_.clear();
    queryActive_ = false;
    activeBindPoint_ = BindPoint::None;
    boundGraphicsPipeline_ = {};
    boundComputePipeline_ = {};
    boundRtPipeline_ = {};
    hasIndexBuffer_ = false;
    for (int i = 0; i < 3; ++i) {
        boundSets_[i].clear();
        boundBindless_[i].clear();
    }
    nextOrdinal_ = 0;
    recordedDraws_ = 0;
    recordedDispatches_ = 0;

    if (level_ == CommandListLevel::Secondary) {
        state_ = CommandListState::InsideRenderPass;
        inRenderPass_ = true;
        currentPassColorFormats_ = inheritedColorFormats_;
        currentPassDepthFormat_ = inheritedDepthFormat_;
        currentPassSampleCount_ = inheritedSampleCount_;
        currentPassDepthReadOnly_ = inheritedDepthReadOnly_;
        uint32_t w = inheritedRenderArea_.width > 0 ? inheritedRenderArea_.width : 1u;
        uint32_t h = inheritedRenderArea_.height > 0 ? inheritedRenderArea_.height : 1u;
        currentPassExtent_ = {w, h};
        Rect area = inheritedRenderArea_;
        if (area.width == 0 && area.height == 0) area = {0, 0, w, h};
        dynamicState_.viewport = Viewport{static_cast<float>(area.x), static_cast<float>(area.y),
                                          static_cast<float>(area.width),
                                          static_cast<float>(area.height), 0.0f, 1.0f};
        dynamicState_.scissor = area;
    } else {
        state_ = CommandListState::Recording;
        inRenderPass_ = false;
    }
    return Result::Success();
}

Result NullCommandList::End() {
    if (state_ == CommandListState::Invalid) {
        return Result::Failure(ErrorCode::InvalidState, "CommandList is Invalid");
    }
    if (state_ == CommandListState::Submitted) {
        return Result::Failure(ErrorCode::AlreadyInUse, "CommandList is Submitted");
    }
    if (level_ == CommandListLevel::Primary) {
        if (inRenderPass_ || state_ == CommandListState::InsideRenderPass) {
            ReportValidation("validation", "CommandList::End called while RenderPass is still open");
            return Result::Failure(ErrorCode::InvalidState, "RenderPass not closed before End");
        }
        if (state_ != CommandListState::Recording) {
            return Result::Failure(ErrorCode::InvalidState, "End requires Recording state");
        }
    } else {
        if (state_ != CommandListState::InsideRenderPass) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "Secondary CommandList::End requires InsideRenderPass state");
        }
    }
    if (queryActive_) {
        ReportValidation("validation", "CommandList::End called while Query is still active");
        return Result::Failure(ErrorCode::InvalidState, "Query not ended before End");
    }
    inRenderPass_ = false;
    state_ = CommandListState::Executable;
    return Result::Success();
}

Result NullCommandList::Reset() {
    if (state_ == CommandListState::Invalid) {
        return Result::Failure(ErrorCode::InvalidState, "CommandList is Invalid");
    }
    if (level_ == CommandListLevel::Primary && state_ == CommandListState::InsideRenderPass) {
        return Result::Failure(ErrorCode::InvalidState,
                               "Cannot Reset Primary CommandList while InsideRenderPass");
    }
    if (state_ == CommandListState::Submitted) {
        if (submittedQueue_ && submittedQueue_->GetCompletedValue() < submittedValue_) {
            return Result::Failure(ErrorCode::AlreadyInUse,
                                   "Cannot Reset CommandList before submission completes");
        }
    } else if (state_ == CommandListState::Recording ||
               state_ == CommandListState::InsideRenderPass) {
        device_->GetDebugLayer()->ReportMessage(Severity::Warning, "validation",
                                                "Reset called on Recording CommandList; discarding");
    }
    state_ = CommandListState::Initial;
    submittedQueue_ = nullptr;
    submittedValue_ = 0;
    inRenderPass_ = false;
    queryActive_ = false;
    hasValidationError_ = false;
    lastValidationError_.clear();
    commands_.clear();
    usageEvents_.clear();
    referencedBindlessHeaps_.clear();
    referencedSecondaries_.clear();
    // 动态状态在 Reset 后恢复默认值（C-30 / T-21）
    dynamicState_ = DynamicStateSnapshot{};
    return Result::Success();
}

void NullCommandList::SetPipeline(Handle<Pipeline> h) {
    if (!EnsureRecording("SetPipeline")) return;
    if (queueType_ == QueueType::Copy) {
        ReportValidation("validation", "SetPipeline unsupported on Copy queue");
        return;
    }
    auto* p = device_->pipelines_.Get(h, device_->GetId());
    if (!p || !p->entry) {
        ReportValidation("validation", "SetPipeline with invalid/stale handle");
        return;
    }
    if (p->entry->status.load(std::memory_order_acquire) != PipelineStatus::Ready) {
        ReportValidation("validation", "SetPipeline with non-Ready (Compiling/Failed) pipeline");
        return;
    }
    if (queueType_ == QueueType::Compute && p->entry->type != PipelineType::Compute) {
        ReportValidation("validation", "Compute queue only allows Compute pipelines");
        return;
    }

    if (p->entry->type == PipelineType::Compute) {
        activeBindPoint_ = BindPoint::Compute;
        boundComputePipeline_ = h;
    } else {
        activeBindPoint_ = BindPoint::Graphics;
        boundGraphicsPipeline_ = h;
        if (inRenderPass_) {
            if (p->entry->sampleCount != currentPassSampleCount_ ||
                p->entry->depthFormat != currentPassDepthFormat_ ||
                p->entry->renderTargetFormats != currentPassColorFormats_) {
                ReportValidation("validation",
                                 "Pipeline attachment formats/sampleCount do not match RenderPass");
                return;
            }
            if (currentPassDepthReadOnly_ && (p->entry->depthWrite || p->entry->stencilWrite)) {
                ReportValidation("validation",
                                 "Read-only depth/stencil pass forbids depthWrite or stencilWrite");
                return;
            }
        }
    }

    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetPipeline;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = h.index;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetRayTracingPipeline(Handle<RayTracingPipeline> h) {
    if (!EnsureRecording("SetRayTracingPipeline")) return;
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "RayTracingPipeline only supported on Graphics queue");
        return;
    }
    if (!device_->GetCaps().rayTracing) {
        ReportValidation("validation", "RayTracing unsupported by Caps");
        return;
    }
    auto* rt = device_->rtPipelines_.Get(h, device_->GetId());
    if (!rt || rt->GetStatus() != PipelineStatus::Ready) {
        ReportValidation("validation", "Invalid or non-Ready RayTracingPipeline");
        return;
    }
    activeBindPoint_ = BindPoint::RayTracing;
    boundRtPipeline_ = h;

    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetRayTracingPipeline;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = h.index;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetBindingSet(uint32_t slot, Handle<BindingSet> h) {
    if (!EnsureRecording("SetBindingSet")) return;
    if (queueType_ == QueueType::Copy) {
        ReportValidation("validation", "SetBindingSet unsupported on Copy queue");
        return;
    }
    if (activeBindPoint_ == BindPoint::None) {
        ReportValidation("binding", "SetBindingSet called before any pipeline is bound");
        return;
    }
    auto* bs = device_->bindingSets_.Get(h, device_->GetId());
    if (!bs) {
        ReportValidation("binding", "Invalid/stale BindingSet handle");
        return;
    }
    int bpIdx = static_cast<int>(activeBindPoint_) - 1;
    boundSets_[bpIdx][slot] = h;

    // 检查是否有未 Flush 的 Upload（C-06 / T-05）并记录资源用途
    for (const auto& item : bs->items) {
        if (item.buffer.IsValid()) {
            if (auto* b = device_->buffers_.Get(item.buffer, device_->GetId())) {
                if (b->hasPendingUnflushedUpload) {
                    ReportValidation("upload", "Buffer used in BindingSet before UploadManager::Flush");
                }
            }
        }
        if (item.textureView.IsValid()) {
            if (auto* tv = device_->textureViews_.Get(item.textureView, device_->GetId())) {
                if (auto* t = device_->textures_.Get(tv->texture, device_->GetId())) {
                    if (t->hasPendingUnflushedUpload) {
                        ReportValidation("upload",
                                         "Texture used in BindingSet before UploadManager::Flush");
                    }
                }
            }
        }
    }

    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetBindingSet;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = slot;
    cmd.u32B = h.index;
    cmd.u32C = h.generation;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetBindlessHeap(uint32_t setSlot, uint32_t bindingBase,
                                      Handle<BindlessHeap> h) {
    if (!EnsureRecording("SetBindlessHeap")) return;
    if (queueType_ == QueueType::Copy) {
        ReportValidation("binding", "SetBindlessHeap unsupported on Copy queue");
        return;
    }
    if (activeBindPoint_ == BindPoint::None) {
        ReportValidation("binding", "SetBindlessHeap called before any pipeline is bound");
        return;
    }
    if (!device_->bindlessHeaps_.Get(h, device_->GetId())) {
        ReportValidation("binding", "Invalid/stale BindlessHeap handle");
        return;
    }
    int bpIdx = static_cast<int>(activeBindPoint_) - 1;
    boundBindless_[bpIdx][{setSlot, bindingBase}] = h;
    referencedBindlessHeaps_.push_back(h);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetBindlessHeap;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bindlessHeap = h;
    cmd.u32A = setSlot;
    cmd.u32B = bindingBase;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetPushConstants(uint32_t offset, std::span<const std::byte> data) {
    if (!EnsureRecording("SetPushConstants")) return;
    if (queueType_ == QueueType::Copy) {
        ReportValidation("validation", "SetPushConstants unsupported on Copy queue");
        return;
    }
    if (activeBindPoint_ == BindPoint::None) {
        ReportValidation("validation", "SetPushConstants called without active pipeline");
        return;
    }
    if ((offset % 4) != 0 || (data.size() % 4) != 0) {
        ReportValidation("validation", "SetPushConstants offset and size must be 4-byte aligned");
        return;
    }
    // 拷贝数据至 IR（5.3 & T-32）
    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetPushConstants;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = offset;
    cmd.payload.assign(data.begin(), data.end());
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetVertexBuffer(uint32_t slot, Handle<Buffer> h, uint64_t offset) {
    if (!EnsureRecording("SetVertexBuffer")) return;
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "SetVertexBuffer only allowed on Graphics queue");
        return;
    }
    if (slot >= device_->GetCaps().maxVertexBuffers) {
        ReportValidation("validation", "VertexBuffer slot exceeds Caps.maxVertexBuffers");
        return;
    }
    auto* b = device_->buffers_.Get(h, device_->GetId());
    if (!b || !Has(b->info.usage, BufferUsage::Vertex) || offset >= b->info.size) {
        ReportValidation("validation", "Invalid VertexBuffer handle, usage, or offset");
        return;
    }
    if (b->hasPendingUnflushedUpload) {
        ReportValidation("upload", "VertexBuffer bound before UploadManager::Flush");
    }

    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Buffer;
    ev.resourceSlot = h.index;
    ev.requiredState = ResourceState::VertexBuffer;
    ev.isWrite = false;
    ev.isTransientAliased = b->isAliasedReuse;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetVertexBuffer;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = h;
    cmd.offsetA = offset;
    cmd.u32A = slot;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetVertexBuffers(uint32_t firstSlot,
                                       std::span<const Handle<Buffer>> buffers,
                                       std::span<const uint64_t> offsets) {
    if (!EnsureRecording("SetVertexBuffers")) return;
    if (buffers.size() != offsets.size() ||
        firstSlot + buffers.size() > device_->GetCaps().maxVertexBuffers) {
        ReportValidation("validation", "SetVertexBuffers length/slot mismatch");
        return;
    }
    for (size_t i = 0; i < buffers.size(); ++i) {
        SetVertexBuffer(firstSlot + static_cast<uint32_t>(i), buffers[i], offsets[i]);
    }
}

void NullCommandList::SetIndexBuffer(Handle<Buffer> h, uint64_t offset, IndexFormat fmt) {
    if (!EnsureRecording("SetIndexBuffer")) return;
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "SetIndexBuffer only allowed on Graphics queue");
        return;
    }
    auto* b = device_->buffers_.Get(h, device_->GetId());
    uint64_t align = (fmt == IndexFormat::UInt16) ? 2 : 4;
    if (!b || !Has(b->info.usage, BufferUsage::Index) || (offset % align) != 0 ||
        offset >= b->info.size) {
        ReportValidation("validation", "Invalid IndexBuffer handle, usage, or alignment");
        return;
    }
    if (b->hasPendingUnflushedUpload) {
        ReportValidation("upload", "IndexBuffer bound before UploadManager::Flush");
    }
    boundIndexBuffer_ = h;
    hasIndexBuffer_ = true;

    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Buffer;
    ev.resourceSlot = h.index;
    ev.requiredState = ResourceState::IndexBuffer;
    ev.isWrite = false;
    ev.isTransientAliased = b->isAliasedReuse;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetIndexBuffer;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = h;
    cmd.offsetA = offset;
    cmd.u32A = static_cast<uint32_t>(fmt);
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetViewport(const Viewport& vp) {
    if (!EnsureRecording("SetViewport")) return;
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "SetViewport only allowed on Graphics queue");
        return;
    }
    if (vp.width <= 0.0f || vp.height <= 0.0f || vp.minDepth < 0.0f || vp.maxDepth > 1.0f ||
        vp.minDepth > vp.maxDepth) {
        ReportValidation("validation", "Invalid Viewport dimensions or depth bounds");
        return;
    }
    dynamicState_.viewport = vp;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetViewport;
    cmd.ordinal = ++nextOrdinal_;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetScissor(const Rect& r) {
    if (!EnsureRecording("SetScissor")) return;
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "SetScissor only allowed on Graphics queue");
        return;
    }
    if (r.x < 0 || r.y < 0) {
        ReportValidation("validation", "Scissor Rect x/y must be >= 0");
        return;
    }
    dynamicState_.scissor = r;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetScissor;
    cmd.ordinal = ++nextOrdinal_;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetStencilReference(uint8_t reference) {
    if (!EnsureRecording("SetStencilReference")) return;
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "SetStencilReference only allowed on Graphics queue");
        return;
    }
    dynamicState_.stencilRef = reference;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetStencilReference;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = reference;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::SetBlendConstants(std::span<const float, 4> rgba) {
    if (!EnsureRecording("SetBlendConstants")) return;
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "SetBlendConstants only allowed on Graphics queue");
        return;
    }
    for (int i = 0; i < 4; ++i) dynamicState_.blendConstants[i] = rgba[i];
    IrCommand cmd{};
    cmd.type = IrCommand::Type::SetBlendConstants;
    cmd.ordinal = ++nextOrdinal_;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::BeginRenderPass(const RenderPassDesc& desc) {
    if (!EnsureRecording("BeginRenderPass")) return;
    if (level_ != CommandListLevel::Primary) {
        ReportValidation("validation", "Secondary CommandList cannot call BeginRenderPass");
        return;
    }
    if (queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "BeginRenderPass only allowed on Graphics queue");
        return;
    }
    if (inRenderPass_) {
        ReportValidation("validation", "Nested BeginRenderPass is forbidden");
        return;
    }
    if (desc.colorAttachments.empty() && !desc.hasDepthStencil) {
        ReportValidation("validation", "Empty RenderPass (no color or depth attachments)");
        return;
    }
    if (desc.colorAttachments.size() > device_->GetCaps().maxColorAttachments) {
        ReportValidation("validation", "Color attachment count exceeds Caps.maxColorAttachments");
        return;
    }

    std::optional<Extent2D> unifiedExtent;
    std::optional<uint32_t> unifiedSamples;
    std::optional<uint32_t> unifiedLayers;
    currentPassColorFormats_.clear();
    currentPassDepthFormat_ = Format::Undefined;
    currentPassDepthReadOnly_ = false;

    auto checkAttachment = [&](const RenderPassAttachment& att, bool isDepth) -> bool {
        auto* tv = device_->textureViews_.Get(att.view, device_->GetId());
        if (!tv) {
            ReportValidation("validation", "Invalid/stale RenderPass attachment view");
            return false;
        }
        auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
        if (!tex) {
            ReportValidation("validation", "RenderPass attachment source texture missing");
            return false;
        }
        if (tv->mipCount != 1 || tv->viewType == TextureViewType::Cube ||
            tv->viewType == TextureViewType::CubeArray) {
            ReportValidation("validation", "RenderPass attachment view must have mipCount==1 and non-Cube type");
            return false;
        }
        if (!isDepth) {
            if (att.readOnly) {
                ReportValidation("validation", "Color attachment cannot set readOnly=true (C-53)");
                return false;
            }
            if (!Has(tex->info.usage, TextureUsage::ColorAttachment)) {
                ReportValidation("validation", "Color attachment texture missing ColorAttachment usage");
                return false;
            }
            if (att.loadOp == LoadOp::Clear && att.clear.kind != ClearValue::Kind::Color) {
                ReportValidation("validation", "Color attachment Clear requires ClearValue::Kind::Color");
                return false;
            }
        } else {
            if (!Has(tex->info.usage, TextureUsage::DepthStencil)) {
                ReportValidation("validation", "Depth attachment texture missing DepthStencil usage");
                return false;
            }
            if (tv->aspect != TextureAspect::All) {
                ReportValidation("validation", "Depth/stencil attachment view must use TextureAspect::All");
                return false;
            }
            if (att.loadOp == LoadOp::Clear && att.clear.kind != ClearValue::Kind::DepthStencil) {
                ReportValidation("validation", "Depth attachment Clear requires ClearValue::Kind::DepthStencil");
                return false;
            }
            if (att.readOnly) {
                if (att.loadOp != LoadOp::Load || att.storeOp != StoreOp::Store ||
                    att.resolveView.IsValid()) {
                    ReportValidation("validation",
                                     "readOnly depth/stencil requires LoadOp::Load, StoreOp::Store, no resolveView (C-53)");
                    return false;
                }
            }
        }

        Extent2D mipExt{
            std::max<uint32_t>(1, tex->info.extent.width >> tv->baseMip),
            std::max<uint32_t>(1, tex->info.extent.height >> tv->baseMip),
        };
        if (!unifiedExtent.has_value()) {
            unifiedExtent = mipExt;
            unifiedSamples = tex->info.sampleCount;
            unifiedLayers = tv->arrayLayerCount;
        } else if (*unifiedExtent != mipExt || *unifiedSamples != tex->info.sampleCount ||
                   *unifiedLayers != tv->arrayLayerCount) {
            ReportValidation("validation",
                             "All RenderPass attachments must share identical extent, sampleCount, and arrayLayerCount (Q-153)");
            return false;
        }

        // resolveView 校验（C-29 & Q-146）
        if (att.resolveView.IsValid()) {
            if (!device_->GetCaps().msaaResolve) {
                ReportValidation("validation", "resolveView requires Caps.msaaResolve");
                return false;
            }
            if (isDepth && !device_->GetCaps().depthResolve) {
                ReportValidation("validation", "Depth resolveView requires Caps.depthResolve");
                return false;
            }
            if (isDepth && !Has(tex->info.usage, TextureUsage::Sampled)) {
                ReportValidation("validation",
                                 "Depth resolveView source texture must declare TextureUsage::Sampled (Q-146)");
                return false;
            }
            auto* rtv = device_->textureViews_.Get(att.resolveView, device_->GetId());
            if (!rtv) {
                ReportValidation("validation", "Invalid resolveView");
                return false;
            }
            auto* rtex = device_->textures_.Get(rtv->texture, device_->GetId());
            if (!rtex || tex->info.sampleCount <= 1 || rtex->info.sampleCount != 1 ||
                rtv->format != tv->format || rtv->mipCount != 1 ||
                rtv->arrayLayerCount != tv->arrayLayerCount) {
                ReportValidation("validation", "resolveView sampleCount/format/range mismatch (C-29)");
                return false;
            }
            Extent2D rExt{
                std::max<uint32_t>(1, rtex->info.extent.width >> rtv->baseMip),
                std::max<uint32_t>(1, rtex->info.extent.height >> rtv->baseMip),
            };
            if (rExt != mipExt) {
                ReportValidation("validation", "resolveView mip extent mismatch");
                return false;
            }
            if ((!isDepth && !Has(rtex->info.usage, TextureUsage::ColorAttachment)) ||
                (isDepth && !Has(rtex->info.usage, TextureUsage::DepthStencil))) {
                ReportValidation("validation", "resolveView texture missing required attachment usage");
                return false;
            }
            UsageEvent rev{};
            rev.kind = UsageEvent::Kind::Texture;
            rev.resourceSlot = rtv->texture.index;
            rev.range = {rtv->baseMip, 1, rtv->baseArrayLayer, 1};
            rev.requiredState = isDepth ? ResourceState::DepthReadWrite : ResourceState::RenderTarget;
            rev.isWrite = true;
            rev.isRenderPassAttachment = false;  // Pass 入口转换
            rev.isTransientAliased = rtex->isAliasedReuse;
            rev.isTransientTexture = rtex->isTransient;
            RecordUsage(rev);
        }

        // 记录附件入口状态转换
        UsageEvent ev{};
        ev.kind = UsageEvent::Kind::Texture;
        ev.resourceSlot = tv->texture.index;
        ev.range = {tv->baseMip, 1, tv->baseArrayLayer, 1};
        if (!isDepth) {
            ev.requiredState = ResourceState::RenderTarget;
            ev.isWrite = true;
            currentPassColorFormats_.push_back(tv->format);
        } else {
            ev.requiredState = att.readOnly ? ResourceState::DepthRead : ResourceState::DepthReadWrite;
            ev.isWrite = !att.readOnly;
            currentPassDepthFormat_ = tv->format;
            currentPassDepthReadOnly_ = att.readOnly;
        }
        ev.isRenderPassAttachment = false;  // Pass 入口需要与 Pass 外清屏同步（Q-74）
        ev.isTransientAliased = tex->isAliasedReuse;
        ev.isTransientTexture = tex->isTransient;
        ev.isTransientLoadOpLoad = (tex->isTransient && att.loadOp == LoadOp::Load);
        RecordUsage(ev);
        return true;
    };

    for (const auto& ca : desc.colorAttachments) {
        if (!checkAttachment(ca, false)) return;
    }
    if (desc.hasDepthStencil) {
        if (!checkAttachment(desc.depthStencil, true)) return;
    }

    currentPassExtent_ = *unifiedExtent;
    currentPassSampleCount_ = *unifiedSamples;

    // renderArea 校验（Q-99）
    Rect area = desc.renderArea;
    if (area.x == 0 && area.y == 0 && area.width == 0 && area.height == 0) {
        area = Rect{0, 0, currentPassExtent_.width, currentPassExtent_.height};
    } else {
        if (area.x < 0 || area.y < 0 || area.width == 0 || area.height == 0 ||
            static_cast<uint32_t>(area.x) + area.width > currentPassExtent_.width ||
            static_cast<uint32_t>(area.y) + area.height > currentPassExtent_.height) {
            ReportValidation("validation", "Invalid RenderPassDesc.renderArea");
            return;
        }
    }

    // 每次 BeginRenderPass 自动重置视口和裁剪为当前 renderArea（C-30 / Q-64）
    dynamicState_.viewport = Viewport{static_cast<float>(area.x), static_cast<float>(area.y),
                                      static_cast<float>(area.width),
                                      static_cast<float>(area.height), 0.0f, 1.0f};
    dynamicState_.scissor = area;
    inRenderPass_ = true;
    state_ = CommandListState::InsideRenderPass;

    IrCommand cmd{};
    cmd.type = IrCommand::Type::BeginRenderPass;
    cmd.ordinal = ++nextOrdinal_;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::EndRenderPass() {
    if (!EnsureRecording("EndRenderPass")) return;
    if (level_ != CommandListLevel::Primary) {
        ReportValidation("validation", "Secondary CommandList cannot call EndRenderPass");
        return;
    }
    if (!inRenderPass_) {
        ReportValidation("validation", "EndRenderPass called without matching BeginRenderPass");
        return;
    }
    if (queryActive_ && activeQueryStartedInPass_) {
        ReportValidation("validation", "Query started inside RenderPass not ended before EndRenderPass");
        return;
    }
    inRenderPass_ = false;
    state_ = CommandListState::Recording;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::EndRenderPass;
    cmd.ordinal = ++nextOrdinal_;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ExecuteSecondary(std::span<CommandList* const> secondaries) {
    if (!EnsureRecording("ExecuteSecondary")) return;
    if (level_ != CommandListLevel::Primary) {
        ReportValidation("validation",
                         "ExecuteSecondary cannot be nested inside a Secondary CommandList");
        return;
    }
    if (!inRenderPass_) {
        ReportValidation("validation", "ExecuteSecondary must be called inside RenderPass");
        return;
    }
    for (CommandList* raw : secondaries) {
        if (!raw) {
            ReportValidation("validation", "ExecuteSecondary received null CommandList");
            return;
        }
        auto* sec = dynamic_cast<NullCommandList*>(raw);
        if (!sec || sec->device_ != device_) {
            ReportValidation("validation", "ExecuteSecondary received foreign CommandList");
            return;
        }
        if (sec->GetLevel() != CommandListLevel::Secondary) {
            ReportValidation("validation", "ExecuteSecondary requires Secondary CommandList");
            return;
        }
        if (sec->GetState() != CommandListState::Executable) {
            ReportValidation("validation",
                             "ExecuteSecondary requires Secondary CommandList in Executable state");
            return;
        }
        if (sec->HasRecordingError()) {
            ReportValidation("validation",
                             "Secondary CommandList has validation error: " +
                                 sec->LastRecordingError());
            return;
        }
        if (sec->inheritedColorFormats_ != currentPassColorFormats_ ||
            sec->inheritedDepthFormat_ != currentPassDepthFormat_ ||
            sec->inheritedSampleCount_ != currentPassSampleCount_ ||
            sec->inheritedDepthReadOnly_ != currentPassDepthReadOnly_) {
            ReportValidation("validation",
                             "Secondary RenderPassInheritanceDesc mismatches Primary RenderPass");
            return;
        }

        uint32_t ordinalBase = nextOrdinal_;
        for (const auto& scmd : sec->commands_) {
            IrCommand copy = scmd;
            copy.ordinal = ordinalBase + scmd.ordinal;
            commands_.push_back(std::move(copy));
        }
        for (const auto& sev : sec->usageEvents_) {
            UsageEvent copy = sev;
            copy.commandOrdinal = ordinalBase + sev.commandOrdinal;
            usageEvents_.push_back(copy);
        }
        nextOrdinal_ = ordinalBase + sec->nextOrdinal_ + 1;
        recordedDraws_ += sec->recordedDraws_;
        recordedDispatches_ += sec->recordedDispatches_;
        for (auto bh : sec->referencedBindlessHeaps_) {
            if (std::find(referencedBindlessHeaps_.begin(), referencedBindlessHeaps_.end(), bh) ==
                referencedBindlessHeaps_.end()) {
                referencedBindlessHeaps_.push_back(bh);
            }
        }
        referencedSecondaries_.push_back(sec);
    }
}

void NullCommandList::Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex,
                           uint32_t firstInstance) {
    if (!EnsureRecording("Draw")) return;
    if (!inRenderPass_) {
        ReportValidation("validation", "Draw must be called inside RenderPass");
        return;
    }
    auto* p = device_->pipelines_.Get(boundGraphicsPipeline_, device_->GetId());
    if (!p || !p->entry || p->entry->type != PipelineType::Graphics) {
        ReportValidation("validation", "Draw requires bound Graphics pipeline");
        return;
    }
    // 同一 RenderPass 内附件连续写标记 isRenderPassAttachment=true（C-48 不插入屏障）
    ++recordedDraws_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::Draw;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = vertexCount;
    cmd.u32B = instanceCount;
    cmd.u32C = firstVertex;
    cmd.u32D = firstInstance;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex,
                                  int32_t vertexOffset, uint32_t firstInstance) {
    if (!EnsureRecording("DrawIndexed")) return;
    if (!inRenderPass_) {
        ReportValidation("validation", "DrawIndexed must be called inside RenderPass");
        return;
    }
    auto* p = device_->pipelines_.Get(boundGraphicsPipeline_, device_->GetId());
    if (!p || !p->entry || p->entry->type != PipelineType::Graphics) {
        ReportValidation("validation", "DrawIndexed requires bound Graphics pipeline");
        return;
    }
    if (!hasIndexBuffer_) {
        ReportValidation("validation", "DrawIndexed requires bound IndexBuffer");
        return;
    }
    ++recordedDraws_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DrawIndexed;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = indexCount;
    cmd.u32B = instanceCount;
    cmd.u32C = firstIndex;
    cmd.u32D = firstInstance;
    cmd.offsetA = static_cast<uint64_t>(vertexOffset);
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DrawIndirect(Handle<Buffer> args, uint64_t offset, uint32_t drawCount,
                                   uint32_t stride) {
    if (!EnsureRecording("DrawIndirect")) return;
    if (!device_->GetCaps().indirectDraw) {
        ReportValidation("validation", "DrawIndirect unsupported by Caps");
        return;
    }
    if (!inRenderPass_) {
        ReportValidation("validation", "DrawIndirect must be called inside RenderPass");
        return;
    }
    auto* b = device_->buffers_.Get(args, device_->GetId());
    if (!b || !Has(b->info.usage, BufferUsage::Indirect) || (offset % 4) != 0 || stride < 16 ||
        (stride % 4) != 0) {
        ReportValidation("validation", "Invalid DrawIndirect args/offset/stride");
        return;
    }
    if (drawCount > device_->GetCaps().maxDrawIndirectCount) {
        ReportValidation("validation", "DrawIndirect drawCount exceeds Caps.maxDrawIndirectCount");
        return;
    }
    if (drawCount > 0 && offset + static_cast<uint64_t>(drawCount - 1) * stride + 16 > b->info.size) {
        ReportValidation("validation", "DrawIndirect args buffer out of bounds");
        return;
    }
    ++recordedDraws_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DrawIndirect;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = args;
    cmd.offsetA = offset;
    cmd.u32A = drawCount;
    cmd.u32B = stride;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DrawIndexedIndirect(Handle<Buffer> args, uint64_t offset, uint32_t drawCount,
                                          uint32_t stride) {
    if (!EnsureRecording("DrawIndexedIndirect")) return;
    if (!device_->GetCaps().indirectDraw || !inRenderPass_ || !hasIndexBuffer_) {
        ReportValidation("validation", "DrawIndexedIndirect precondition failed");
        return;
    }
    auto* b = device_->buffers_.Get(args, device_->GetId());
    if (!b || !Has(b->info.usage, BufferUsage::Indirect) || (offset % 4) != 0 || stride < 20 ||
        (stride % 4) != 0 || drawCount > device_->GetCaps().maxDrawIndirectCount) {
        ReportValidation("validation", "Invalid DrawIndexedIndirect parameters");
        return;
    }
    ++recordedDraws_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DrawIndexedIndirect;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = args;
    cmd.offsetA = offset;
    cmd.u32A = drawCount;
    cmd.u32B = stride;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DrawIndexedIndirectCount(Handle<Buffer> args, uint64_t argsOffset,
                                               Handle<Buffer> countBuffer, uint64_t countOffset,
                                               uint32_t maxDrawCount, uint32_t stride) {
    if (!EnsureRecording("DrawIndexedIndirectCount")) return;
    if (!device_->GetCaps().multiDrawIndirectCount || !inRenderPass_ || !hasIndexBuffer_) {
        ReportValidation("validation", "DrawIndexedIndirectCount precondition failed");
        return;
    }
    auto* b = device_->buffers_.Get(args, device_->GetId());
    auto* cb = device_->buffers_.Get(countBuffer, device_->GetId());
    if (!b || !Has(b->info.usage, BufferUsage::Indirect) || (argsOffset % 4) != 0 ||
        !cb || !Has(cb->info.usage, BufferUsage::Indirect) || (countOffset % 4) != 0 ||
        countOffset + 4 > cb->info.size || stride < 20 || (stride % 4) != 0 ||
        maxDrawCount > device_->GetCaps().maxDrawIndirectCount) {
        ReportValidation("validation", "Invalid DrawIndexedIndirectCount parameters");
        return;
    }
    ++recordedDraws_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DrawIndexedIndirectCount;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = args;
    cmd.offsetA = argsOffset;
    cmd.bufB = countBuffer;
    cmd.offsetB = countOffset;
    cmd.u32A = maxDrawCount;
    cmd.u32B = stride;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
    if (!EnsureRecording("Dispatch")) return;
    if (queueType_ == QueueType::Copy || inRenderPass_) {
        ReportValidation("validation", "Dispatch must be outside RenderPass on Graphics/Compute queue");
        return;
    }
    auto* p = device_->pipelines_.Get(boundComputePipeline_, device_->GetId());
    if (!p || !p->entry || p->entry->type != PipelineType::Compute) {
        ReportValidation("validation", "Dispatch requires bound Compute pipeline");
        return;
    }
    // 对已绑定 StorageBuffer 记录写/读用途以触发 WAW/UAV 屏障（C-48 / T-33）
    for (const auto& [slot, bsh] : boundSets_[static_cast<int>(BindPoint::Compute) - 1]) {
        if (auto* bs = device_->bindingSets_.Get(bsh, device_->GetId())) {
            auto* bl = device_->bindingLayouts_.Get(bs->layout, device_->GetId());
            if (!bl) continue;
            for (const auto& item : bs->items) {
                for (const auto& li : bl->items) {
                    if (li.binding != item.binding) continue;
                    if (li.type == BindingType::StorageBuffer && item.buffer.IsValid()) {
                        UsageEvent ev{};
                        ev.kind = UsageEvent::Kind::Buffer;
                        ev.resourceSlot = item.buffer.index;
                        ev.requiredState = ResourceState::StorageReadWrite;
                        ev.isWrite = true;
                        RecordUsage(ev);
                    } else if (li.type == BindingType::ReadOnlyStorageBuffer && item.buffer.IsValid()) {
                        UsageEvent ev{};
                        ev.kind = UsageEvent::Kind::Buffer;
                        ev.resourceSlot = item.buffer.index;
                        ev.requiredState = ResourceState::StorageRead;
                        ev.isWrite = false;
                        RecordUsage(ev);
                    } else if (li.type == BindingType::AccelerationStructure &&
                               item.accelerationStructure.IsValid()) {
                        UsageEvent gsync{};
                        gsync.isGlobalAsSync = true;
                        RecordUsage(gsync);
                    }
                }
            }
        }
    }

    ++recordedDispatches_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::Dispatch;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = x;
    cmd.u32B = y;
    cmd.u32C = z;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DispatchIndirect(Handle<Buffer> args, uint64_t offset) {
    if (!EnsureRecording("DispatchIndirect")) return;
    if (!device_->GetCaps().indirectDispatch || queueType_ == QueueType::Copy || inRenderPass_) {
        ReportValidation("validation", "DispatchIndirect precondition failed");
        return;
    }
    auto* b = device_->buffers_.Get(args, device_->GetId());
    if (!b || !Has(b->info.usage, BufferUsage::Indirect) || (offset % 4) != 0 ||
        offset + 12 > b->info.size) {
        ReportValidation("validation", "Invalid DispatchIndirect args");
        return;
    }
    ++recordedDispatches_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DispatchIndirect;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = args;
    cmd.offsetA = offset;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DispatchMesh(uint32_t x, uint32_t y, uint32_t z) {
    if (!EnsureRecording("DispatchMesh")) return;
    if (!inRenderPass_ || queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "DispatchMesh must be inside RenderPass on Graphics queue");
        return;
    }
    auto* p = device_->pipelines_.Get(boundGraphicsPipeline_, device_->GetId());
    if (!p || !p->entry || p->entry->type != PipelineType::Mesh) {
        ReportValidation("validation", "DispatchMesh requires bound Mesh pipeline");
        return;
    }
    ++recordedDraws_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DispatchMesh;
    cmd.ordinal = ++nextOrdinal_;
    cmd.u32A = x;
    cmd.u32B = y;
    cmd.u32C = z;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DispatchMeshIndirect(Handle<Buffer> args, uint64_t offset) {
    if (!EnsureRecording("DispatchMeshIndirect")) return;
    if (!device_->GetCaps().meshShaderIndirect || !inRenderPass_ ||
        queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "DispatchMeshIndirect unsupported or outside RenderPass");
        return;
    }
    auto* p = device_->pipelines_.Get(boundGraphicsPipeline_, device_->GetId());
    if (!p || !p->entry || p->entry->type != PipelineType::Mesh) {
        ReportValidation("validation", "DispatchMeshIndirect requires bound Mesh pipeline");
        return;
    }
    auto* b = device_->buffers_.Get(args, device_->GetId());
    if (!b || !Has(b->info.usage, BufferUsage::Indirect) || (offset % 4) != 0 ||
        offset + 12 > b->info.size) {
        ReportValidation("validation", "Invalid DispatchMeshIndirect args");
        return;
    }
    ++recordedDraws_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DispatchMeshIndirect;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = args;
    cmd.offsetA = offset;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::BuildAccelerationStructure(const AccelerationStructureBuildDesc& desc) {
    if (!EnsureRecording("BuildAccelerationStructure")) return;
    if ((!device_->GetCaps().rayTracing && !device_->GetCaps().rayQuery) ||
        queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportValidation("validation", "BuildAccelerationStructure precondition failed");
        return;
    }
    auto* dst = device_->accelStructs_.Get(desc.dst, device_->GetId());
    if (!dst) {
        ReportValidation("validation", "Invalid AccelerationStructure handle");
        return;
    }
    if (desc.mode == AccelerationStructureBuildMode::Update) {
        if (!dst->allowUpdate || !device_->GetCaps().rayTracingUpdate) {
            ReportValidation("validation", "AS does not allow Update");
            return;
        }
    }
    if (dst->type == AccelerationStructureType::TopLevel) {
        if (desc.mode == AccelerationStructureBuildMode::Build) {
            auto* ib = device_->buffers_.Get(desc.instanceBuffer, device_->GetId());
            if (!ib || !Has(ib->info.usage, BufferUsage::AccelerationStructureInput) ||
                desc.instanceCount == 0 || desc.instanceCount > dst->maxInstanceCount ||
                (desc.instanceOffset % 16) != 0 ||
                desc.instanceOffset + static_cast<uint64_t>(desc.instanceCount) * 64 > ib->info.size) {
                ReportValidation("validation", "Invalid TLAS instanceBuffer/count/offset");
                return;
            }
        } else {
            // Update: 允许都为空表示沿用；若非空则 instanceCount 不得变化（Q-69）
            bool hasBuf = desc.instanceBuffer.IsValid();
            if (hasBuf != (desc.instanceCount > 0)) {
                ReportValidation("validation", "TLAS Update requires both or neither instanceBuffer/count");
                return;
            }
            if (hasBuf) {
                if (dst->builtInstanceCount > 0 && desc.instanceCount != dst->builtInstanceCount) {
                    ReportValidation("validation", "TLAS Update cannot change instanceCount (C-40)");
                    return;
                }
                auto* ib = device_->buffers_.Get(desc.instanceBuffer, device_->GetId());
                if (!ib || !Has(ib->info.usage, BufferUsage::AccelerationStructureInput) ||
                    (desc.instanceOffset % 16) != 0) {
                    ReportValidation("validation", "Invalid TLAS Update instanceBuffer");
                    return;
                }
            }
        }
        // TLAS 构建前同步队列内挂起的 BLAS 写（5.20 / Q-80）
        UsageEvent gsync{};
        gsync.isGlobalAsSync = true;
        RecordUsage(gsync);
    } else {
        // BottomLevel
        if (desc.mode == AccelerationStructureBuildMode::Build) {
            if (desc.geometries.size() != dst->geomSigs.size()) {
                ReportValidation("validation", "BLAS Build geometry count mismatch");
                return;
            }
        } else if (!desc.geometries.empty() && desc.geometries.size() != dst->geomSigs.size()) {
            ReportValidation("validation", "BLAS Update geometry count mismatch (C-40)");
            return;
        }
        for (size_t i = 0; i < desc.geometries.size(); ++i) {
            const auto& g = desc.geometries[i];
            const auto& sig = dst->geomSigs[i];
            if (g.kind != sig.kind) {
                ReportValidation("validation", "BLAS geometry kind mismatch (C-40)");
                return;
            }
            if (g.kind == GeometryDesc::Kind::Triangles) {
                const auto& t = g.triangles;
                auto* vb = device_->buffers_.Get(t.vertexBuffer, device_->GetId());
                if (!vb || !Has(vb->info.usage, BufferUsage::AccelerationStructureInput) ||
                    (t.vertexOffset % 4) != 0 || (t.vertexStride != 12 && t.vertexStride != 16) ||
                    t.vertexCount == 0 || t.vertexCount > sig.maxVertexCount) {
                    ReportValidation("validation", "Invalid BLAS triangle vertex buffer/count");
                    return;
                }
                bool isIndexed = t.indexCount > 0;
                if (isIndexed != sig.indexed || (isIndexed && t.indexFormat != sig.indexFormat)) {
                    ReportValidation("validation", "BLAS Build/Update cannot change index mode/format");
                    return;
                }
                if (isIndexed) {
                    auto* ib = device_->buffers_.Get(t.indexBuffer, device_->GetId());
                    uint64_t idxAlign = (t.indexFormat == IndexFormat::UInt16) ? 2 : 4;
                    if (!ib || !Has(ib->info.usage, BufferUsage::AccelerationStructureInput) ||
                        (t.indexOffset % idxAlign) != 0 || (t.indexCount % 3) != 0 ||
                        t.indexCount > sig.maxIndexCount) {
                        ReportValidation("validation", "Invalid BLAS triangle index buffer/count");
                        return;
                    }
                } else if (t.indexBuffer.IsValid() || (t.vertexCount % 3) != 0) {
                    ReportValidation("validation", "Non-indexed BLAS triangles invalid");
                    return;
                }
                if (desc.mode == AccelerationStructureBuildMode::Update && sig.builtVertexCount > 0 &&
                    (t.vertexCount != sig.builtVertexCount || t.indexCount != sig.builtIndexCount)) {
                    ReportValidation("validation", "BLAS Update cannot change primitive counts (C-40)");
                    return;
                }
            } else {
                const auto& a = g.aabbs;
                auto* ab = device_->buffers_.Get(a.buffer, device_->GetId());
                if (!ab || !Has(ab->info.usage, BufferUsage::AccelerationStructureInput) ||
                    a.count == 0 || a.count > sig.maxAabbCount || (a.offset % 8) != 0 ||
                    (a.stride % 8) != 0 || a.stride < 24) {
                    ReportValidation("validation", "Invalid BLAS AABB buffer/count/stride");
                    return;
                }
                if (desc.mode == AccelerationStructureBuildMode::Update && sig.builtAabbCount > 0 &&
                    a.count != sig.builtAabbCount) {
                    ReportValidation("validation", "BLAS Update cannot change AABB count (C-40)");
                    return;
                }
            }
        }
    }

    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::AccelerationStructure;
    ev.resourceSlot = desc.dst.index;
    ev.requiredState = ResourceState::AccelerationStructureWrite;
    ev.isWrite = true;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::BuildAccelerationStructure;
    cmd.ordinal = ++nextOrdinal_;
    cmd.asDst = desc.dst;
    cmd.asBuildMode = desc.mode;
    cmd.bufA = desc.instanceBuffer;
    cmd.offsetA = desc.instanceOffset;
    cmd.u32A = desc.instanceCount;
    cmd.asGeometries.assign(desc.geometries.begin(), desc.geometries.end());
    commands_.push_back(std::move(cmd));
}

void NullCommandList::CopyAccelerationStructure(Handle<AccelerationStructure> dstH,
                                                Handle<AccelerationStructure> srcH,
                                                AccelerationStructureCopyMode mode) {
    if (!EnsureRecording("CopyAccelerationStructure")) return;
    if ((!device_->GetCaps().rayTracing && !device_->GetCaps().rayQuery) ||
        queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportValidation("validation", "CopyAccelerationStructure precondition failed");
        return;
    }
    auto* dst = device_->accelStructs_.Get(dstH, device_->GetId());
    auto* src = device_->accelStructs_.Get(srcH, device_->GetId());
    if (!dst || !src || dst->type != src->type) {
        ReportValidation("validation", "Invalid dst/src AccelerationStructure in Copy");
        return;
    }
    if (mode == AccelerationStructureCopyMode::Clone) {
        if (dst->sizeBytes < src->sizeBytes ||
            (dst->allowUpdate && !src->allowUpdate) ||
            (dst->allowCompaction && !src->allowCompaction)) {
            ReportValidation("validation", "Clone target size or flags incompatible with src");
            return;
        }
    } else {
        if (!device_->GetCaps().rayTracingCompaction || !dst->isCompactTarget ||
            dst->compactSource != srcH) {
            ReportValidation("validation", "Compact target invalid or compactSource mismatch");
            return;
        }
    }

    UsageEvent sev{};
    sev.kind = UsageEvent::Kind::AccelerationStructure;
    sev.resourceSlot = srcH.index;
    sev.requiredState = ResourceState::AccelerationStructureRead;
    sev.isWrite = false;
    RecordUsage(sev);

    UsageEvent dev{};
    dev.kind = UsageEvent::Kind::AccelerationStructure;
    dev.resourceSlot = dstH.index;
    dev.requiredState = ResourceState::AccelerationStructureWrite;
    dev.isWrite = true;
    RecordUsage(dev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::CopyAccelerationStructure;
    cmd.ordinal = ++nextOrdinal_;
    cmd.asDst = dstH;
    cmd.asSrc = srcH;
    cmd.asCopyMode = mode;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DispatchRays(const DispatchRaysDesc& desc) {
    if (!EnsureRecording("DispatchRays")) return;
    if (!device_->GetCaps().rayTracing || queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportValidation("validation", "DispatchRays must be outside RenderPass on Graphics queue");
        return;
    }
    if (!boundRtPipeline_.IsValid()) {
        ReportValidation("validation", "DispatchRays requires bound RayTracingPipeline (C-42)");
        return;
    }
    auto* sbt = device_->sbts_.Get(desc.sbt, device_->GetId());
    if (!sbt || !sbt->IsBuilt() || sbt->pipeline != boundRtPipeline_) {
        ReportValidation("validation", "DispatchRays SBT unbuilt or pipeline mismatch (C-42)");
        return;
    }
    if (desc.width == 0 || desc.height == 0 || desc.depth == 0) {
        ReportValidation("validation", "DispatchRays dimensions must be > 0");
        return;
    }
    uint64_t totalInv = static_cast<uint64_t>(desc.width) * desc.height * desc.depth;
    if (device_->GetCaps().maxRayDispatchInvocations != kUnlimited &&
        totalInv > device_->GetCaps().maxRayDispatchInvocations) {
        ReportValidation("validation", "DispatchRays invocations exceed Caps");
        return;
    }
    // 四个区域索引校验（Q-83）
    if (desc.rayGenIndex >= sbt->GetRecordCount(SbtRegion::RayGen)) {
        ReportValidation("validation", "DispatchRays rayGenIndex out of bounds");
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
        ReportValidation("validation", "DispatchRays region index out of bounds");
        return;
    }

    UsageEvent gsync{};
    gsync.isGlobalAsSync = true;
    RecordUsage(gsync);

    ++recordedDispatches_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DispatchRays;
    cmd.ordinal = ++nextOrdinal_;
    cmd.sbt = desc.sbt;
    cmd.u32A = desc.width;
    cmd.u32B = desc.height;
    cmd.u32C = desc.depth;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::DispatchRaysIndirect(const DispatchRaysIndirectDesc& desc) {
    if (!EnsureRecording("DispatchRaysIndirect")) return;
    if (!device_->GetCaps().rayTracing || !device_->GetCaps().rayTracingIndirect ||
        queueType_ != QueueType::Graphics || inRenderPass_) {
        ReportValidation("validation", "DispatchRaysIndirect unsupported or inside RenderPass");
        return;
    }
    auto* sbt = device_->sbts_.Get(desc.sbt, device_->GetId());
    if (!sbt || !sbt->IsBuilt() || sbt->pipeline != boundRtPipeline_) {
        ReportValidation("validation", "DispatchRaysIndirect SBT unbuilt or pipeline mismatch");
        return;
    }
    auto* args = device_->buffers_.Get(desc.args, device_->GetId());
    if (!args || !Has(args->info.usage, BufferUsage::Indirect) ||
        !Has(args->info.usage, BufferUsage::Storage) || (desc.argsOffset % 4) != 0 ||
        desc.argsOffset + 12 > args->info.size) {
        ReportValidation("validation",
                         "DispatchRaysIndirect args must have Indirect|Storage usage and 4B alignment (Q-132)");
        return;
    }
    ++recordedDispatches_;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DispatchRaysIndirect;
    cmd.ordinal = ++nextOrdinal_;
    cmd.sbt = desc.sbt;
    cmd.bufA = desc.args;
    cmd.offsetA = desc.argsOffset;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::CopyBuffer(Handle<Buffer> dstH, uint64_t dstOffset, Handle<Buffer> srcH,
                                 uint64_t srcOffset, uint64_t size) {
    if (!EnsureRecording("CopyBuffer")) return;
    if (inRenderPass_) {
        ReportValidation("validation", "CopyBuffer forbidden inside RenderPass");
        return;
    }
    if (dstH == srcH) {
        ReportValidation("validation", "CopyBuffer forbids src == dst (Q-121)");
        return;
    }
    auto* dst = device_->buffers_.Get(dstH, device_->GetId());
    auto* src = device_->buffers_.Get(srcH, device_->GetId());
    if (!dst || !src || !Has(dst->info.usage, BufferUsage::CopyDst) ||
        !Has(src->info.usage, BufferUsage::CopySrc)) {
        ReportValidation("validation", "CopyBuffer missing CopySrc/CopyDst usage");
        return;
    }
    if (size == 0 || (size % 4) != 0 || (dstOffset % 4) != 0 || (srcOffset % 4) != 0 ||
        dstOffset + size > dst->info.size || srcOffset + size > src->info.size) {
        ReportValidation("validation", "CopyBuffer alignment/size/bounds invalid");
        return;
    }

    UsageEvent sev{};
    sev.kind = UsageEvent::Kind::Buffer;
    sev.resourceSlot = srcH.index;
    sev.requiredState = ResourceState::CopySrc;
    sev.isWrite = false;
    sev.isTransientAliased = src->isAliasedReuse;
    RecordUsage(sev);

    UsageEvent dev{};
    dev.kind = UsageEvent::Kind::Buffer;
    dev.resourceSlot = dstH.index;
    dev.requiredState = ResourceState::CopyDst;
    dev.isWrite = true;
    dev.isTransientAliased = dst->isAliasedReuse;
    RecordUsage(dev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::CopyBuffer;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = dstH;
    cmd.bufB = srcH;
    cmd.offsetA = dstOffset;
    cmd.offsetB = srcOffset;
    cmd.size = size;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::CopyTexture(const CopyTextureDesc& desc) {
    if (!EnsureRecording("CopyTexture")) return;
    if (inRenderPass_) {
        ReportValidation("validation", "CopyTexture forbidden inside RenderPass");
        return;
    }
    auto* dst = device_->textures_.Get(desc.dst, device_->GetId());
    auto* src = device_->textures_.Get(desc.src, device_->GetId());
    if (!dst || !src || !Has(dst->info.usage, TextureUsage::CopyDst) ||
        !Has(src->info.usage, TextureUsage::CopySrc)) {
        ReportValidation("validation", "CopyTexture invalid handle or missing CopySrc/CopyDst");
        return;
    }
    if (desc.dstRange.mipCount != 1 || desc.dstRange.arrayLayerCount != 1 ||
        desc.srcRange.mipCount != 1 || desc.srcRange.arrayLayerCount != 1) {
        ReportValidation("validation", "CopyTexture requires explicit single subresource (count==1)");
        return;
    }
    if (desc.dst == desc.src && desc.dstRange.baseMip == desc.srcRange.baseMip &&
        desc.dstRange.baseArrayLayer == desc.srcRange.baseArrayLayer) {
        ReportValidation("validation", "CopyTexture forbids same-subresource self-copy (Q-121)");
        return;
    }
    if (src->info.sampleCount != dst->info.sampleCount ||
        !AreFormatsCopyCompatible(src->info.format, dst->info.format)) {
        ReportValidation("validation", "CopyTexture sampleCount or format incompatible");
        return;
    }
    FormatInfo fi = GetStaticFormatInfo(src->info.format, TextureAspect::All);
    if (fi.depth && fi.stencil && desc.aspect != TextureAspect::All) {
        ReportValidation("validation", "Combined depth/stencil CopyTexture requires TextureAspect::All");
        return;
    }
    if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.depth == 0 ||
        desc.dstOffset.x < 0 || desc.dstOffset.y < 0 || desc.dstOffset.z < 0 ||
        desc.srcOffset.x < 0 || desc.srcOffset.y < 0 || desc.srcOffset.z < 0) {
        ReportValidation("validation", "CopyTexture offset/extent invalid");
        return;
    }

    UsageEvent sev{};
    sev.kind = UsageEvent::Kind::Texture;
    sev.resourceSlot = desc.src.index;
    sev.range = desc.srcRange;
    sev.requiredState = ResourceState::CopySrc;
    sev.isWrite = false;
    sev.isTransientAliased = src->isAliasedReuse;
    RecordUsage(sev);

    UsageEvent dev{};
    dev.kind = UsageEvent::Kind::Texture;
    dev.resourceSlot = desc.dst.index;
    dev.range = desc.dstRange;
    dev.requiredState = ResourceState::CopyDst;
    dev.isWrite = true;
    dev.isTransientAliased = dst->isAliasedReuse;
    RecordUsage(dev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::CopyTexture;
    cmd.ordinal = ++nextOrdinal_;
    cmd.texA = desc.dst;
    cmd.texB = desc.src;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::CopyBufferToTexture(const CopyBufferTextureDesc& desc) {
    if (!EnsureRecording("CopyBufferToTexture")) return;
    if (inRenderPass_) {
        ReportValidation("validation", "CopyBufferToTexture forbidden inside RenderPass");
        return;
    }
    auto* buf = device_->buffers_.Get(desc.buffer, device_->GetId());
    auto* tex = device_->textures_.Get(desc.texture, device_->GetId());
    if (!buf || !tex || !Has(buf->info.usage, BufferUsage::CopySrc) ||
        !Has(tex->info.usage, TextureUsage::CopyDst) || tex->info.sampleCount != 1 ||
        desc.range.mipCount != 1 || desc.range.arrayLayerCount != 1) {
        ReportValidation("validation", "CopyBufferToTexture precondition failed");
        return;
    }
    FormatInfo fi = GetStaticFormatInfo(tex->info.format, desc.aspect);
    if (fi.bytesPerBlock == 0) {
        ReportValidation("validation", "CopyBufferToTexture invalid format/aspect (C-54)");
        return;
    }
    const auto& caps = device_->GetCaps();
    if ((desc.bufferOffset % caps.minBufferCopyOffsetAlignment) != 0 ||
        (desc.bufferOffset % fi.bytesPerBlock) != 0 ||
        ((fi.depth || fi.stencil) && (desc.bufferOffset % 4) != 0)) {
        ReportValidation("validation", "CopyBufferToTexture bufferOffset alignment violation (C-51)");
        return;
    }
    if (desc.rowPitch != 0 &&
        ((desc.rowPitch % caps.minBufferCopyRowPitchAlignment) != 0 ||
         (desc.rowPitch % fi.bytesPerBlock) != 0)) {
        ReportValidation("validation", "CopyBufferToTexture rowPitch alignment violation (C-51)");
        return;
    }

    UsageEvent sev{};
    sev.kind = UsageEvent::Kind::Buffer;
    sev.resourceSlot = desc.buffer.index;
    sev.requiredState = ResourceState::CopySrc;
    sev.isWrite = false;
    RecordUsage(sev);

    UsageEvent dev{};
    dev.kind = UsageEvent::Kind::Texture;
    dev.resourceSlot = desc.texture.index;
    dev.range = desc.range;
    dev.requiredState = ResourceState::CopyDst;
    dev.isWrite = true;
    RecordUsage(dev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::CopyBufferToTexture;
    cmd.ordinal = ++nextOrdinal_;
    cmd.copyBufTex = desc;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::CopyTextureToBuffer(const CopyBufferTextureDesc& desc) {
    if (!EnsureRecording("CopyTextureToBuffer")) return;
    if (inRenderPass_) {
        ReportValidation("validation", "CopyTextureToBuffer forbidden inside RenderPass");
        return;
    }
    auto* buf = device_->buffers_.Get(desc.buffer, device_->GetId());
    auto* tex = device_->textures_.Get(desc.texture, device_->GetId());
    if (!buf || !tex || !Has(buf->info.usage, BufferUsage::CopyDst) ||
        !Has(tex->info.usage, TextureUsage::CopySrc) || tex->info.sampleCount != 1 ||
        desc.range.mipCount != 1 || desc.range.arrayLayerCount != 1) {
        ReportValidation("validation", "CopyTextureToBuffer precondition failed");
        return;
    }
    FormatInfo fi = GetStaticFormatInfo(tex->info.format, desc.aspect);
    if (fi.bytesPerBlock == 0) {
        ReportValidation("validation", "CopyTextureToBuffer invalid format/aspect (C-54)");
        return;
    }
    const auto& caps = device_->GetCaps();
    if ((desc.bufferOffset % caps.minBufferCopyOffsetAlignment) != 0 ||
        (desc.bufferOffset % fi.bytesPerBlock) != 0 ||
        ((fi.depth || fi.stencil) && (desc.bufferOffset % 4) != 0)) {
        ReportValidation("validation", "CopyTextureToBuffer bufferOffset alignment violation (C-51)");
        return;
    }
    if (desc.rowPitch != 0 &&
        ((desc.rowPitch % caps.minBufferCopyRowPitchAlignment) != 0 ||
         (desc.rowPitch % fi.bytesPerBlock) != 0)) {
        ReportValidation("validation", "CopyTextureToBuffer rowPitch alignment violation (C-51)");
        return;
    }

    UsageEvent sev{};
    sev.kind = UsageEvent::Kind::Texture;
    sev.resourceSlot = desc.texture.index;
    sev.range = desc.range;
    sev.requiredState = ResourceState::CopySrc;
    sev.isWrite = false;
    RecordUsage(sev);

    UsageEvent dev{};
    dev.kind = UsageEvent::Kind::Buffer;
    dev.resourceSlot = desc.buffer.index;
    dev.requiredState = ResourceState::CopyDst;
    dev.isWrite = true;
    RecordUsage(dev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::CopyTextureToBuffer;
    cmd.ordinal = ++nextOrdinal_;
    cmd.copyBufTex = desc;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ResolveTexture(const ResolveTextureDesc& desc) {
    if (!EnsureRecording("ResolveTexture")) return;
    if (inRenderPass_ || queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "ResolveTexture must be outside RenderPass on Graphics queue");
        return;
    }
    auto* src = device_->textures_.Get(desc.src, device_->GetId());
    auto* dst = device_->textures_.Get(desc.dst, device_->GetId());
    if (!src || !dst || src->info.sampleCount <= 1 || dst->info.sampleCount != 1 ||
        src->info.format != dst->info.format ||
        (dst->info.type != TextureType::Texture2D && dst->info.type != TextureType::Cube) ||
        desc.srcRange.mipCount != 1 || desc.srcRange.arrayLayerCount != 1 ||
        desc.dstRange.mipCount != 1 || desc.dstRange.arrayLayerCount != 1 ||
        !Has(src->info.usage, TextureUsage::CopySrc) ||
        !Has(dst->info.usage, TextureUsage::CopyDst)) {
        ReportValidation("validation", "ResolveTexture parameters/sampleCount/usage invalid (C-29)");
        return;
    }
    FormatInfo fi = GetStaticFormatInfo(src->info.format, TextureAspect::All);
    if (fi.depth || fi.stencil) {
        if (!device_->GetCaps().depthResolve ||
            !Has(src->info.usage, TextureUsage::Sampled) ||
            !Has(src->info.usage, TextureUsage::DepthStencil) ||
            !Has(dst->info.usage, TextureUsage::DepthStencil)) {
            ReportValidation("validation", "Depth ResolveTexture missing depthResolve or required usage");
            return;
        }
    }

    UsageEvent sev{};
    sev.kind = UsageEvent::Kind::Texture;
    sev.resourceSlot = desc.src.index;
    sev.range = desc.srcRange;
    sev.requiredState = ResourceState::ResolveSrc;
    sev.isWrite = false;
    RecordUsage(sev);

    UsageEvent dev{};
    dev.kind = UsageEvent::Kind::Texture;
    dev.resourceSlot = desc.dst.index;
    dev.range = desc.dstRange;
    dev.requiredState = ResourceState::ResolveDst;
    dev.isWrite = true;
    RecordUsage(dev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::ResolveTexture;
    cmd.ordinal = ++nextOrdinal_;
    cmd.texA = desc.dst;
    cmd.texB = desc.src;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ClearRenderTarget(Handle<TextureView> viewH, const ClearValue& cv) {
    if (!EnsureRecording("ClearRenderTarget")) return;
    if (inRenderPass_ || queueType_ != QueueType::Graphics || cv.kind != ClearValue::Kind::Color) {
        ReportValidation("validation", "ClearRenderTarget precondition failed");
        return;
    }
    auto* tv = device_->textureViews_.Get(viewH, device_->GetId());
    if (!tv || tv->mipCount != 1 || tv->viewType == TextureViewType::Cube ||
        tv->viewType == TextureViewType::CubeArray) {
        ReportValidation("validation", "ClearRenderTarget invalid view");
        return;
    }
    auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
    if (!tex || !Has(tex->info.usage, TextureUsage::ColorAttachment)) {
        ReportValidation("validation", "ClearRenderTarget missing ColorAttachment usage");
        return;
    }

    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Texture;
    ev.resourceSlot = tv->texture.index;
    ev.range = {tv->baseMip, 1, tv->baseArrayLayer, 1};
    ev.requiredState = ResourceState::RenderTarget;
    ev.isWrite = true;
    ev.isRenderPassAttachment = false;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::ClearRenderTarget;
    cmd.ordinal = ++nextOrdinal_;
    cmd.viewA = viewH;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ClearDepthStencil(Handle<TextureView> viewH, float /*depth*/,
                                        uint8_t /*stencil*/) {
    if (!EnsureRecording("ClearDepthStencil")) return;
    if (inRenderPass_ || queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "ClearDepthStencil must be outside RenderPass on Graphics queue");
        return;
    }
    auto* tv = device_->textureViews_.Get(viewH, device_->GetId());
    if (!tv || tv->mipCount != 1 || tv->aspect != TextureAspect::All ||
        tv->viewType == TextureViewType::Cube || tv->viewType == TextureViewType::CubeArray) {
        ReportValidation("validation", "ClearDepthStencil invalid view or aspect");
        return;
    }
    auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
    if (!tex || !Has(tex->info.usage, TextureUsage::DepthStencil)) {
        ReportValidation("validation", "ClearDepthStencil missing DepthStencil usage");
        return;
    }

    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Texture;
    ev.resourceSlot = tv->texture.index;
    ev.range = {tv->baseMip, 1, tv->baseArrayLayer, 1};
    ev.requiredState = ResourceState::DepthWrite;
    ev.isWrite = true;
    ev.isRenderPassAttachment = false;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::ClearDepthStencil;
    cmd.ordinal = ++nextOrdinal_;
    cmd.viewA = viewH;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ClearBuffer(Handle<Buffer> bufH, uint64_t offset, uint64_t size,
                                  uint32_t value) {
    if (!EnsureRecording("ClearBuffer")) return;
    if (inRenderPass_) {
        ReportValidation("validation", "ClearBuffer forbidden inside RenderPass");
        return;
    }
    auto* b = device_->buffers_.Get(bufH, device_->GetId());
    if (!b || b->info.memory != MemoryType::GpuOnly || !Has(b->info.usage, BufferUsage::CopyDst)) {
        ReportValidation("validation", "ClearBuffer requires GpuOnly buffer with CopyDst usage");
        return;
    }
    uint64_t resolvedSize = (size == 0) ? (b->info.size - offset) : size;
    if (offset >= b->info.size || resolvedSize == 0 || (offset % 4) != 0 ||
        (resolvedSize % 4) != 0 || offset + resolvedSize > b->info.size) {
        ReportValidation("validation", "ClearBuffer offset/size alignment or bounds invalid");
        return;
    }

    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Buffer;
    ev.resourceSlot = bufH.index;
    ev.requiredState = ResourceState::CopyDst;
    ev.isWrite = true;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::ClearBuffer;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = bufH;
    cmd.offsetA = offset;
    cmd.size = resolvedSize;
    cmd.u32A = value;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ResetQueryPool(Handle<QueryPool> poolH, uint32_t first, uint32_t count) {
    if (!EnsureRecording("ResetQueryPool")) return;
    if (inRenderPass_) {
        ReportValidation("validation", "ResetQueryPool forbidden inside RenderPass");
        return;
    }
    auto* qp = device_->queryPools_.Get(poolH, device_->GetId());
    if (!qp || count == 0 || first + count > qp->count) {
        ReportValidation("validation", "ResetQueryPool invalid handle or range");
        return;
    }
    if (qp->lastWriteQueue && qp->lastWriteQueue->GetCompletedValue() < qp->lastWriteValue) {
        ReportValidation("validation", "Cannot ResetQueryPool while still in flight on GPU (C-26)");
        return;
    }

    IrCommand cmd{};
    cmd.type = IrCommand::Type::ResetQueryPool;
    cmd.ordinal = ++nextOrdinal_;
    cmd.queryPool = poolH;
    cmd.u32A = first;
    cmd.u32B = count;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::BeginQuery(Handle<QueryPool> poolH, uint32_t index) {
    if (!EnsureRecording("BeginQuery")) return;
    auto* qp = device_->queryPools_.Get(poolH, device_->GetId());
    if (!qp || index >= qp->count) {
        ReportValidation("validation", "BeginQuery invalid handle or index");
        return;
    }
    if (qp->type == QueryType::Timestamp) {
        ReportValidation("validation", "BeginQuery cannot be used with Timestamp QueryPool");
        return;
    }
    if (qp->type == QueryType::Occlusion && (!inRenderPass_ || queueType_ != QueueType::Graphics)) {
        ReportValidation("validation", "Occlusion query only allowed inside RenderPass on Graphics queue");
        return;
    }
    if (qp->type == QueryType::PipelineStatistics && queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "PipelineStatistics query only allowed on Graphics queue (Q-152)");
        return;
    }
    if (queryActive_) {
        ReportValidation("validation", "Nested BeginQuery is forbidden");
        return;
    }
    queryActive_ = true;
    activeQueryPool_ = poolH;
    activeQueryIndex_ = index;
    activeQueryStartedInPass_ = inRenderPass_;

    IrCommand cmd{};
    cmd.type = IrCommand::Type::BeginQuery;
    cmd.ordinal = ++nextOrdinal_;
    cmd.queryPool = poolH;
    cmd.u32A = index;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::EndQuery(Handle<QueryPool> poolH, uint32_t index) {
    if (!EnsureRecording("EndQuery")) return;
    if (!queryActive_ || activeQueryPool_ != poolH || activeQueryIndex_ != index ||
        activeQueryStartedInPass_ != inRenderPass_) {
        ReportValidation("validation", "EndQuery does not match active BeginQuery or crossed RenderPass");
        return;
    }
    queryActive_ = false;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::EndQuery;
    cmd.ordinal = ++nextOrdinal_;
    cmd.queryPool = poolH;
    cmd.u32A = index;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::WriteTimestamp(Handle<QueryPool> poolH, uint32_t index,
                                     TimestampPoint /*point*/) {
    if (!EnsureRecording("WriteTimestamp")) return;
    if (inRenderPass_) {
        ReportValidation("validation", "WriteTimestamp forbidden inside RenderPass (Q-113)");
        return;
    }
    if (queueType_ == QueueType::Copy && !device_->GetCaps().timestampAtBlit) {
        ReportValidation("validation", "WriteTimestamp on Copy queue requires Caps.timestampAtBlit");
        return;
    }
    auto* qp = device_->queryPools_.Get(poolH, device_->GetId());
    if (!qp || index >= qp->count || qp->type != QueryType::Timestamp) {
        ReportValidation("validation", "WriteTimestamp invalid handle, index, or non-Timestamp pool");
        return;
    }

    IrCommand cmd{};
    cmd.type = IrCommand::Type::WriteTimestamp;
    cmd.ordinal = ++nextOrdinal_;
    cmd.queryPool = poolH;
    cmd.u32A = index;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::PrepareForPresent(Handle<SwapChain> scH, uint32_t imageIndex) {
    if (!EnsureRecording("PrepareForPresent")) return;
    if (inRenderPass_ || queueType_ != QueueType::Graphics) {
        ReportValidation("validation", "PrepareForPresent must be outside RenderPass on Graphics queue");
        return;
    }
    auto* sc = device_->swapChains_.Get(scH, device_->GetId());
    if (!sc || imageIndex >= sc->GetImageCount()) {
        ReportValidation("validation", "PrepareForPresent invalid SwapChain or imageIndex");
        return;
    }
    Handle<Texture> img = sc->GetImage(imageIndex);
    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Texture;
    ev.resourceSlot = img.index;
    ev.range = {0, 1, 0, 1};
    ev.requiredState = ResourceState::Present;
    ev.isWrite = false;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::PrepareForPresent;
    cmd.ordinal = ++nextOrdinal_;
    cmd.swapChain = scH;
    cmd.u32A = imageIndex;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ResourceBarrier(const BarrierDesc& b) {
    if (!EnsureRecording("ResourceBarrier")) return;
    if (inRenderPass_) {
        ReportValidation("barrier", "ResourceBarrier forbidden inside RenderPass");
        return;
    }
    int specified = (b.buffer.IsValid() ? 1 : 0) + (b.texture.IsValid() ? 1 : 0) +
                    (b.accelerationStructure.IsValid() ? 1 : 0);
    if (specified != 1) {
        ReportValidation("barrier", "BarrierDesc must specify exactly one of buffer/texture/AS");
        return;
    }

    auto checkQueueState = [&](ResourceState st) -> bool {
        if (queueType_ == QueueType::Copy) {
            return st == ResourceState::Undefined || st == ResourceState::Common ||
                   st == ResourceState::CopySrc || st == ResourceState::CopyDst;
        }
        if (queueType_ == QueueType::Compute) {
            return st != ResourceState::RenderTarget && st != ResourceState::DepthRead &&
                   st != ResourceState::DepthWrite && st != ResourceState::DepthReadWrite &&
                   st != ResourceState::ResolveSrc && st != ResourceState::ResolveDst &&
                   st != ResourceState::Present && st != ResourceState::VertexBuffer &&
                   st != ResourceState::IndexBuffer;
        }
        return true;
    };
    if (!b.queueOwnershipTransfer && (!checkQueueState(b.before) || !checkQueueState(b.after))) {
        ReportValidation("barrier", "ResourceBarrier state unsupported on current QueueType (Q-104)");
        return;
    }

    UsageEvent ev{};
    ev.isManualBarrier = true;
    ev.manualBefore = b.before;
    ev.requiredState = b.after;
    ev.isWrite = (b.after == ResourceState::StorageWrite ||
                  b.after == ResourceState::StorageReadWrite ||
                  b.after == ResourceState::CopyDst || b.after == ResourceState::RenderTarget ||
                  b.after == ResourceState::DepthWrite ||
                  b.after == ResourceState::DepthReadWrite ||
                  b.after == ResourceState::AccelerationStructureWrite);

    if (b.buffer.IsValid()) {
        auto* buf = device_->buffers_.Get(b.buffer, device_->GetId());
        if (!buf) {
            ReportValidation("barrier", "BarrierDesc invalid buffer handle");
            return;
        }
        ev.kind = UsageEvent::Kind::Buffer;
        ev.resourceSlot = b.buffer.index;
        ev.isTransientAliased = buf->isAliasedReuse;
    } else if (b.texture.IsValid()) {
        auto* tex = device_->textures_.Get(b.texture, device_->GetId());
        if (!tex) {
            ReportValidation("barrier", "BarrierDesc invalid texture handle");
            return;
        }
        ev.kind = UsageEvent::Kind::Texture;
        ev.resourceSlot = b.texture.index;
        ev.range = b.range;
        ev.isTransientAliased = tex->isAliasedReuse;
    } else {
        auto* as = device_->accelStructs_.Get(b.accelerationStructure, device_->GetId());
        if (!as || b.queueOwnershipTransfer) {
            ReportValidation("barrier", "BarrierDesc invalid AS handle or queueOwnershipTransfer");
            return;
        }
        ev.kind = UsageEvent::Kind::AccelerationStructure;
        ev.resourceSlot = b.accelerationStructure.index;
    }
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::ResourceBarrier;
    cmd.ordinal = ++nextOrdinal_;
    cmd.barrier = b;
    commands_.push_back(std::move(cmd));
}

void NullCommandList::ResourceBarriers(std::span<const BarrierDesc> barriers) {
    for (const auto& b : barriers) {
        ResourceBarrier(b);
    }
}

void NullCommandList::BeginDebugLabel(const char* name) {
    if (!EnsureRecording("BeginDebugLabel")) return;
    if (!enableDebugLabels_) return;
    IrCommand cmd{};
    cmd.type = IrCommand::Type::DebugLabel;
    cmd.ordinal = ++nextOrdinal_;
    cmd.label = name ? name : "";
    commands_.push_back(std::move(cmd));
}

void NullCommandList::EndDebugLabel() {
    if (!EnsureRecording("EndDebugLabel")) return;
}

void NullCommandList::AppendUploadBufferCommand(Handle<Buffer> dst, uint64_t offset,
                                                std::vector<std::byte> bytes) {
    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Buffer;
    ev.resourceSlot = dst.index;
    ev.requiredState = ResourceState::CopyDst;
    ev.isWrite = true;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::UploadBufferCopy;
    cmd.ordinal = ++nextOrdinal_;
    cmd.bufA = dst;
    cmd.offsetA = offset;
    cmd.payload = std::move(bytes);
    commands_.push_back(std::move(cmd));
}

void NullCommandList::AppendUploadTextureCommand(Handle<Texture> dst,
                                                 std::vector<std::byte> bytes) {
    UsageEvent ev{};
    ev.kind = UsageEvent::Kind::Texture;
    ev.resourceSlot = dst.index;
    ev.range = {0, 1, 0, 1};
    ev.requiredState = ResourceState::CopyDst;
    ev.isWrite = true;
    RecordUsage(ev);

    IrCommand cmd{};
    cmd.type = IrCommand::Type::UploadTextureCopy;
    cmd.ordinal = ++nextOrdinal_;
    cmd.texA = dst;
    cmd.payload = std::move(bytes);
    commands_.push_back(std::move(cmd));
}

void NullCommandList::AppendReadbackCopyCommand(const CopyBufferTextureDesc& desc) {
    CopyTextureToBuffer(desc);
}

}  // namespace rhi::null_backend
