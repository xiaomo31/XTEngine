#include "null_internal.h"

#include <algorithm>
#include <cstring>

namespace rhi::null_backend {

// ============================================================================
// 4.5 NullUploadManager
// ============================================================================
Result NullUploadManager::UploadBuffer(const UploadBufferDesc& desc,
                                       std::span<const std::byte> data) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;

    ErrorCode ec = device_->buffers_.Validate(desc.buffer, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    NullBufferObj* buf = device_->buffers_.Get(desc.buffer, device_->GetId());

    if (buf->info.memory != MemoryType::GpuOnly) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "UploadBuffer only allows MemoryType::GpuOnly buffers");
    }
    if (!Has(buf->info.usage, BufferUsage::CopyDst)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "UploadBuffer target missing BufferUsage::CopyDst");
    }
    uint64_t uploadSize = (desc.size == 0) ? data.size() : desc.size;
    if (uploadSize == 0 || uploadSize != data.size()) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "UploadBuffer size must be > 0 and match data.size()");
    }
    if ((desc.offset % 4) != 0 || (uploadSize % 4) != 0) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "UploadBuffer offset and size must be 4-byte aligned (C-51)");
    }
    if (desc.offset + uploadSize > buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadBuffer range out of bounds");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (pendingBytes_.load(std::memory_order_relaxed) + uploadSize > kStagingBudgetBytes) {
        return Result::Failure(ErrorCode::OutOfMemory, "UploadManager staging budget exceeded");
    }

    PendingOp op{};
    op.isBuffer = true;
    op.buffer = desc.buffer;
    op.offset = desc.offset;
    op.data.assign(data.begin(), data.end());
    pending_.push_back(std::move(op));
    pendingBytes_.fetch_add(uploadSize, std::memory_order_acq_rel);
    buf->hasPendingUnflushedUpload = true;
    return Result::Success();
}

Result NullUploadManager::UploadTexture(const UploadTextureDesc& desc) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!desc.data) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture data is null");
    }

    ErrorCode ec = device_->textures_.Validate(desc.texture, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    NullTextureObj* tex = device_->textures_.Get(desc.texture, device_->GetId());
    if (tex->info.sampleCount != 1 || !Has(tex->info.usage, TextureUsage::CopyDst)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "UploadTexture requires sampleCount==1 and TextureUsage::CopyDst");
    }

    // Aspect 校验（4.5 契约 17 & C-54）
    FormatInfo baseFi = GetStaticFormatInfo(tex->info.format, TextureAspect::All);
    if (!baseFi.depth && !baseFi.stencil) {
        if (desc.aspect != TextureAspect::All) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Non-depth/stencil UploadTexture requires TextureAspect::All");
        }
    } else if (baseFi.depth && baseFi.stencil) {
        if (desc.aspect == TextureAspect::All) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Combined depth/stencil UploadTexture forbids TextureAspect::All (C-54)");
        }
    }
    FormatInfo fi = GetStaticFormatInfo(tex->info.format, desc.aspect);
    if (fi.bytesPerBlock == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid UploadTexture format/aspect");
    }

    if (desc.mipCount == 0 || desc.arrayLayerCount == 0 ||
        (desc.mipCount > 1 && desc.arrayLayerCount > 1)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "UploadTexture invalid mipCount/arrayLayerCount");
    }
    if (desc.mip + desc.mipCount > tex->info.mipLevels ||
        desc.arrayLayer + desc.arrayLayerCount > tex->info.arrayLayers) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture mip/layer out of bounds");
    }
    if (fi.compressed && desc.mipCount > 1) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Compressed texture upload supports only 1 mip per call");
    }
    if (tex->info.arrayLayers == 1 && (desc.arrayLayerCount != 1 || desc.arrayLayerPitch != 0)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Non-array texture forbids arrayLayerCount!=1 or arrayLayerPitch!=0");
    }
    if (desc.mipCount > 1 &&
        (desc.rowPitch != 0 || desc.slicePitch != 0 || desc.arrayLayerPitch != 0)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Multi-mip UploadTexture requires tightly packed (pitches == 0)");
    }

    Extent3D mipExt{
        std::max<uint32_t>(1, tex->info.extent.width >> desc.mip),
        std::max<uint32_t>(1, tex->info.extent.height >> desc.mip),
        std::max<uint32_t>(1, tex->info.extent.depth >> desc.mip),
    };
    Extent3D ext = desc.extent;
    if (ext.width == 0 && ext.height == 0 && ext.depth == 1) {
        ext = mipExt;
    } else if (ext.width == 0 || ext.height == 0 || ext.depth == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid UploadTexture extent");
    }
    if (ext.width > mipExt.width || ext.height > mipExt.height || ext.depth > mipExt.depth) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture extent exceeds mip extent");
    }
    if (fi.compressed) {
        bool wOk = (ext.width % fi.blockExtent.width == 0) || (ext.width == mipExt.width);
        bool hOk = (ext.height % fi.blockExtent.height == 0) || (ext.height == mipExt.height);
        if (!wOk || !hOk) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Compressed UploadTexture extent must be block-aligned or full mip");
        }
    }

    uint64_t bx = (ext.width + fi.blockExtent.width - 1) / fi.blockExtent.width;
    uint64_t by = (ext.height + fi.blockExtent.height - 1) / fi.blockExtent.height;
    uint64_t tightRow = bx * fi.bytesPerBlock;
    uint64_t rowPitch = (desc.rowPitch == 0) ? tightRow : desc.rowPitch;
    if (rowPitch < tightRow || (rowPitch % fi.bytesPerBlock) != 0) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "UploadTexture rowPitch must cover extent and align to bytesPerBlock");
    }
    uint64_t slicePitch = (desc.slicePitch == 0) ? (rowPitch * by) : desc.slicePitch;
    if (slicePitch < rowPitch * by) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture slicePitch too small");
    }
    uint64_t layerPitch =
        (desc.arrayLayerPitch == 0) ? (slicePitch * ext.depth) : desc.arrayLayerPitch;
    if (layerPitch < slicePitch * ext.depth) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture arrayLayerPitch too small");
    }
    uint64_t requiredBytes = layerPitch * desc.arrayLayerCount;
    if (desc.dataSize < requiredBytes) {
        return Result::Failure(ErrorCode::InvalidArgument, "UploadTexture dataSize too small");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (pendingBytes_.load(std::memory_order_relaxed) + requiredBytes > kStagingBudgetBytes) {
        return Result::Failure(ErrorCode::OutOfMemory, "UploadManager staging budget exceeded");
    }

    PendingOp op{};
    op.isBuffer = false;
    op.texture = desc.texture;
    op.data.resize(static_cast<size_t>(requiredBytes));
    std::memcpy(op.data.data(), desc.data, static_cast<size_t>(requiredBytes));
    pending_.push_back(std::move(op));
    pendingBytes_.fetch_add(requiredBytes, std::memory_order_acq_rel);
    tex->hasPendingUnflushedUpload = true;
    return Result::Success();
}

Result NullUploadManager::Flush(CommandList& list) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    auto* cl = dynamic_cast<NullCommandList*>(&list);
    if (!cl) return Result::Failure(ErrorCode::InvalidArgument, "Foreign CommandList");
    if (cl->GetState() != CommandListState::Recording) {
        return Result::Failure(ErrorCode::InvalidState, "UploadManager::Flush requires Recording CommandList");
    }
    if (cl->IsInRenderPass()) {
        return Result::Failure(ErrorCode::InvalidState, "UploadManager::Flush forbidden inside RenderPass");
    }

    std::vector<PendingOp> batch;
    uint64_t bytes = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_.empty()) return Result::Success();
        batch.swap(pending_);
        bytes = pendingBytes_.exchange(0, std::memory_order_acq_rel);
    }

    for (auto& op : batch) {
        if (op.isBuffer) {
            if (auto* b = device_->buffers_.Get(op.buffer, device_->GetId())) {
                b->hasPendingUnflushedUpload = false;
            }
            cl->AppendUploadBufferCommand(op.buffer, op.offset, std::move(op.data));
        } else {
            if (auto* t = device_->textures_.Get(op.texture, device_->GetId())) {
                t->hasPendingUnflushedUpload = false;
            }
            cl->AppendUploadTextureCommand(op.texture, std::move(op.data));
        }
    }
    if (device_->statsEnabled_) {
        device_->statUploadFlushes_.fetch_add(1, std::memory_order_relaxed);
        device_->statUploadBytes_.fetch_add(bytes, std::memory_order_relaxed);
    }
    return Result::Success();
}

// ============================================================================
// 4.6 NullReadbackManager
// ============================================================================
static uint64_t AlignUpU64(uint64_t v, uint64_t a) {
    if (a <= 1) return v;
    return (v + a - 1) / a * a;
}

Result NullReadbackManager::Enqueue(CommandList& list, const ReadbackDesc& desc,
                                    ReadbackTicket* out) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!out) return Result::Failure(ErrorCode::InvalidArgument, "ReadbackTicket out is null");
    *out = {};

    auto* cl = dynamic_cast<NullCommandList*>(&list);
    if (!cl || cl->GetState() != CommandListState::Recording || cl->IsInRenderPass()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "ReadbackManager::Enqueue requires Recording CommandList outside RenderPass");
    }

    ErrorCode bec = device_->buffers_.Validate(desc.stagingBuffer, device_->GetId());
    if (bec != ErrorCode::Ok) return Result::Failure(bec);
    NullBufferObj* buf = device_->buffers_.Get(desc.stagingBuffer, device_->GetId());
    if (buf->info.memory != MemoryType::Readback || !Has(buf->info.usage, BufferUsage::CopyDst)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Readback stagingBuffer must be MemoryType::Readback with CopyDst");
    }

    if (desc.srcBuffer.IsValid()) {
        ErrorCode sec = device_->buffers_.Validate(desc.srcBuffer, device_->GetId());
        if (sec != ErrorCode::Ok) return Result::Failure(sec);
        NullBufferObj* src = device_->buffers_.Get(desc.srcBuffer, device_->GetId());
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

    ErrorCode tec = device_->textures_.Validate(desc.texture, device_->GetId());
    if (tec != ErrorCode::Ok) return Result::Failure(tec);

    NullTextureObj* tex = device_->textures_.Get(desc.texture, device_->GetId());
    if (!Has(tex->info.usage, TextureUsage::CopySrc) || tex->info.sampleCount != 1) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "Readback texture must have CopySrc usage and sampleCount==1");
    }
    if (desc.mip >= tex->info.mipLevels || desc.arrayLayer >= tex->info.arrayLayers) {
        return Result::Failure(ErrorCode::InvalidArgument, "Readback mip/arrayLayer out of bounds");
    }

    FormatInfo baseFi = GetStaticFormatInfo(tex->info.format, TextureAspect::All);
    if (!baseFi.depth && !baseFi.stencil) {
        if (desc.aspect != TextureAspect::All) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Non-depth/stencil Readback requires TextureAspect::All");
        }
    } else if (baseFi.depth && baseFi.stencil && desc.aspect == TextureAspect::All) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Combined depth/stencil Readback forbids TextureAspect::All (C-54)");
    }
    FormatInfo fi = GetStaticFormatInfo(tex->info.format, desc.aspect);
    if (fi.bytesPerBlock == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid Readback format/aspect");
    }

    const auto& caps = device_->GetCaps();
    if ((desc.bufferOffset % caps.minBufferCopyOffsetAlignment) != 0 ||
        (desc.bufferOffset % fi.bytesPerBlock) != 0 ||
        ((fi.depth || fi.stencil) && (desc.bufferOffset % 4) != 0)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Readback bufferOffset alignment violation (C-51)");
    }

    Extent3D mipExt{
        std::max<uint32_t>(1, tex->info.extent.width >> desc.mip),
        std::max<uint32_t>(1, tex->info.extent.height >> desc.mip),
        std::max<uint32_t>(1, tex->info.extent.depth >> desc.mip),
    };
    Extent3D ext = desc.extent;
    if (ext.width == 0 && ext.height == 0 && ext.depth == 1) {
        ext = mipExt;
    } else if (ext.width == 0 || ext.height == 0 || ext.depth == 0 ||
               ext.width > mipExt.width || ext.height > mipExt.height || ext.depth > mipExt.depth) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid Readback extent");
    }

    uint32_t bx = (ext.width + fi.blockExtent.width - 1) / fi.blockExtent.width;
    uint32_t by = (ext.height + fi.blockExtent.height - 1) / fi.blockExtent.height;
    uint32_t tightRow = bx * fi.bytesPerBlock;

    uint64_t resolvedRowPitch = desc.rowPitch;
    if (resolvedRowPitch != 0) {
        if (resolvedRowPitch < tightRow ||
            (resolvedRowPitch % caps.minBufferCopyRowPitchAlignment) != 0 ||
            (resolvedRowPitch % fi.bytesPerBlock) != 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Readback rowPitch alignment/size invalid");
        }
    } else {
        uint64_t aligned = AlignUpU64(tightRow, caps.minBufferCopyRowPitchAlignment);
        aligned = AlignUpU64(aligned, fi.bytesPerBlock);
        resolvedRowPitch = (aligned == tightRow) ? 0 : aligned;
    }

    uint64_t totalRows = static_cast<uint64_t>(by) * ext.depth;
    uint64_t tightSize = static_cast<uint64_t>(tightRow) * totalRows;
    uint64_t stagingSize =
        (resolvedRowPitch == 0) ? tightSize : ((totalRows - 1) * resolvedRowPitch + tightRow);
    if (desc.bufferOffset + stagingSize > buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Readback stagingBuffer too small for extent/rowPitch");
    }

    CopyBufferTextureDesc cdesc{};
    cdesc.buffer = desc.stagingBuffer;
    cdesc.bufferOffset = desc.bufferOffset;
    cdesc.rowPitch = resolvedRowPitch;
    cdesc.texture = desc.texture;
    cdesc.range = {desc.mip, 1, desc.arrayLayer, 1};
    cdesc.aspect = desc.aspect;
    cdesc.extent = ext;
    cl->AppendReadbackCopyCommand(cdesc);

    out->ready = {};
    out->stagingBuffer = desc.stagingBuffer;
    out->bufferOffset = desc.bufferOffset;
    out->size = tightSize;
    out->stagingSize = stagingSize;
    out->rowPitch = resolvedRowPitch;
    out->tightRowBytes = tightRow;
    out->rowCount = by;
    out->extent = ext;
    return Result::Success();
}

Result NullReadbackManager::Register(const SubmissionToken& ready, ReadbackTicket& ticket) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!device_->IsIssuedQueueSubmitToken(ready)) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Readback Register requires an issued queue SubmissionToken");
    }
    if (ticket.ready.IsValid() || ticket.size == 0) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "ReadbackTicket already registered or size==0");
    }
    ErrorCode bec = device_->buffers_.Validate(ticket.stagingBuffer, device_->GetId());
    if (bec != ErrorCode::Ok) return Result::Failure(ErrorCode::InvalidArgument, "Invalid stagingBuffer");
    NullBufferObj* buf = device_->buffers_.Get(ticket.stagingBuffer, device_->GetId());

    uint64_t actualStagingBytes = (ticket.rowPitch == 0) ? ticket.size : ticket.stagingSize;
    if (ticket.rowPitch > 0) {
        if (ticket.tightRowBytes == 0 || ticket.rowCount == 0 || ticket.extent.depth == 0 ||
            ticket.rowPitch < ticket.tightRowBytes) {
            return Result::Failure(ErrorCode::InvalidArgument, "Invalid strided ReadbackTicket fields");
        }
        uint64_t totalRows = static_cast<uint64_t>(ticket.rowCount) * ticket.extent.depth;
        if (ticket.size != static_cast<uint64_t>(ticket.tightRowBytes) * totalRows) {
            return Result::Failure(ErrorCode::InvalidArgument, "ReadbackTicket size mismatch");
        }
        uint64_t minStaging = (totalRows - 1) * ticket.rowPitch + ticket.tightRowBytes;
        if (ticket.stagingSize < minStaging) {
            return Result::Failure(ErrorCode::InvalidArgument, "ReadbackTicket stagingSize too small");
        }
    }
    if (ticket.bufferOffset + actualStagingBytes > buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "ReadbackTicket exceeds stagingBuffer size");
    }
    ticket.ready = ready;
    return Result::Success();
}

Result NullReadbackManager::WaitFor(const ReadbackTicket& ticket, std::span<std::byte> out,
                                    uint64_t timeoutNs) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    if (!device_->IsIssuedQueueSubmitToken(ticket.ready)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid ReadbackTicket.ready token");
    }
    if (out.size() < ticket.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "Output buffer smaller than ticket.size");
    }
    if (!device_->IsTokenComplete(ticket.ready)) {
        if (timeoutNs == 0) {
            return Result::Failure(ErrorCode::NotReady, "Readback submission not complete");
        }
        Result wr = device_->WaitForToken(ticket.ready, timeoutNs);
        if (!wr.ok()) return wr;
    }

    NullBufferObj* buf = device_->buffers_.Get(ticket.stagingBuffer, device_->GetId());
    if (!buf) return Result::Failure(ErrorCode::StaleHandle, "Readback stagingBuffer destroyed");

    if (ticket.rowPitch == 0) {
        if (ticket.bufferOffset + ticket.size <= buf->data.size()) {
            std::memcpy(out.data(), buf->data.data() + ticket.bufferOffset,
                        static_cast<size_t>(ticket.size));
        }
    } else {
        uint64_t totalRows = static_cast<uint64_t>(ticket.rowCount) * ticket.extent.depth;
        for (uint64_t row = 0; row < totalRows; ++row) {
            uint64_t srcOff = ticket.bufferOffset + row * ticket.rowPitch;
            uint64_t dstOff = row * ticket.tightRowBytes;
            if (srcOff + ticket.tightRowBytes <= buf->data.size() &&
                dstOff + ticket.tightRowBytes <= out.size()) {
                std::memcpy(out.data() + dstOff, buf->data.data() + srcOff, ticket.tightRowBytes);
            }
        }
    }
    return Result::Success();
}

}  // namespace rhi::null_backend
