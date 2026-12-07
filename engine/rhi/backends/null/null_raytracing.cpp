#include "null_internal.h"

#include <cstring>

namespace rhi::null_backend {

// ============================================================================
// 4.16 & 5.18 AccelerationStructure
// ============================================================================
static uint64_t AlignUp64(uint64_t v, uint64_t a) {
    return (v + a - 1) / a * a;
}

Result NullDevice::GetAccelerationStructureBuildSizes(const AccelerationStructureDesc& desc,
                                                      AccelerationStructureBuildFlags /*flags*/,
                                                      AccelerationStructureBuildSizes* out) const {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!out) return Result::Failure(ErrorCode::InvalidArgument, "out is null");
    *out = {};
    if (!caps_.rayTracing && !caps_.rayQuery) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing/RayQuery unsupported by Caps");
    }
    if (desc.allowUpdate && !caps_.rayTracingUpdate) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Update unsupported");
    }
    if (desc.allowCompaction && !caps_.rayTracingCompaction) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Compaction unsupported");
    }

    uint64_t primCount = 0;
    if (desc.type == AccelerationStructureType::TopLevel) {
        if (desc.maxInstanceCount == 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "TopLevel AS requires maxInstanceCount > 0");
        }
        primCount = desc.maxInstanceCount;
    } else {
        if (desc.geometries.empty()) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "BottomLevel AS requires non-empty geometries");
        }
        for (const auto& g : desc.geometries) {
            if (g.kind == GeometryDesc::Kind::Triangles) {
                const auto& t = g.triangles;
                if (t.vertexCount == 0 || (t.vertexStride != 12 && t.vertexStride != 16)) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Invalid triangle vertexCount/vertexStride");
                }
                if (t.indexCount > 0) {
                    if ((t.indexCount % 3) != 0) {
                        return Result::Failure(ErrorCode::InvalidArgument,
                                               "Indexed triangle indexCount must be multiple of 3");
                    }
                    primCount += t.indexCount / 3;
                } else {
                    if ((t.vertexCount % 3) != 0) {
                        return Result::Failure(ErrorCode::InvalidArgument,
                                               "Non-indexed triangle vertexCount must be multiple of 3");
                    }
                    primCount += t.vertexCount / 3;
                }
            } else {
                const auto& a = g.aabbs;
                if (a.count == 0 || a.stride < 24 || (a.stride % 8) != 0) {
                    return Result::Failure(ErrorCode::InvalidArgument, "Invalid AABB geometry desc");
                }
                primCount += a.count;
            }
        }
    }

    out->resultBytes = AlignUp64(256ull + primCount * 128ull, 256);
    out->buildScratchBytes = AlignUp64(256ull + primCount * 64ull, 256);
    out->updateScratchBytes = desc.allowUpdate ? AlignUp64(256ull + primCount * 32ull, 256) : 0;
    return Result::Success();
}

Result NullDevice::GetAccelerationStructureCompactedSize(Handle<AccelerationStructure> srcH,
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
    if (!src->allowCompaction) {
        return Result::Failure(ErrorCode::Unsupported, "Source AS created with allowCompaction=false");
    }
    if (!src->IsBuildCompleteOnCpu()) {
        return Result::Failure(ErrorCode::NotReady, "Source AS build not yet complete on CPU");
    }
    *out = src->compactedSizeBytes;
    return Result::Success();
}

Result NullDevice::CreateAccelerationStructure(const AccelerationStructureDesc& desc,
                                               Handle<AccelerationStructure>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.rayTracing && !caps_.rayQuery) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing/RayQuery unsupported by Caps");
    }
    if (desc.allowUpdate && !caps_.rayTracingUpdate) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Update unsupported");
    }
    if (desc.allowCompaction && !caps_.rayTracingCompaction) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing Compaction unsupported");
    }

    auto obj = std::make_unique<NullAccelerationStructureObj>();
    obj->type = desc.type;
    obj->allowUpdate = desc.allowUpdate;
    obj->allowCompaction = desc.allowCompaction;

    if (desc.explicitSize > 0) {
        // Compact 目标校验（C-49 & 4.16 契约 1）
        if (desc.allowUpdate || desc.allowCompaction) {
            return Result::Failure(ErrorCode::InvalidArgument,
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
        if (src->type != desc.type || desc.explicitSize < src->compactedSizeBytes) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Compact target type mismatch or explicitSize < compactedSize");
        }
        obj->isCompactTarget = true;
        obj->compactSource = desc.compactSource;
        obj->sizeBytes = desc.explicitSize;
        obj->compactedSizeBytes = desc.explicitSize;
        obj->maxInstanceCount = src->maxInstanceCount;
        obj->geomSigs = src->geomSigs;
    } else {
        AccelerationStructureBuildSizes sz{};
        r = GetAccelerationStructureBuildSizes(desc, AccelerationStructureBuildFlags::None, &sz);
        if (!r.ok()) return r;
        obj->sizeBytes = sz.resultBytes;
        obj->compactedSizeBytes = AlignUp64(std::max<uint64_t>(256, sz.resultBytes / 2), 256);
        obj->maxInstanceCount = desc.maxInstanceCount;
        if (desc.type == AccelerationStructureType::BottomLevel) {
            for (const auto& g : desc.geometries) {
                NullAccelerationStructureObj::GeomSignature sig{};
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

    obj->deviceAddress =
        nextDeviceAddress_.fetch_add(AlignUp64(obj->sizeBytes, 256), std::memory_order_acq_rel);
    out = accelStructs_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 4.18 RayTracingPipeline
// ============================================================================
Result NullDevice::CreateRayTracingPipeline(const RayTracingPipelineDesc& desc,
                                            Handle<RayTracingPipeline>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.rayTracing && !caps_.rayQuery) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing/RayQuery unsupported by Caps");
    }
    ErrorCode lec = pipelineLayouts_.Validate(desc.layout, id_);
    if (lec != ErrorCode::Ok) return Result::Failure(lec);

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
    if (caps_.maxRayAttributeSize != kUnlimited && desc.maxAttributeSize > caps_.maxRayAttributeSize) {
        return Result::Failure(ErrorCode::Unsupported, "maxAttributeSize exceeds Caps");
    }

    bool hasRayGen = false;
    std::vector<Handle<Shader>> usedShaders;
    auto checkSh = [&](Handle<Shader> h, ShaderStage st) -> Result {
        ErrorCode ec = shaders_.Validate(h, id_);
        if (ec != ErrorCode::Ok) return Result::Failure(ec);
        auto* s = shaders_.Get(h, id_);
        if (s->stage != st) {
            return Result::Failure(ErrorCode::InvalidArgument, "ShaderGroup stage mismatch");
        }
        usedShaders.push_back(h);
        return Result::Success();
    };

    for (const auto& g : desc.groups) {
        if (g.type == ShaderStage::RayGen || g.type == ShaderStage::Miss ||
            g.type == ShaderStage::Callable) {
            if (!g.shader.IsValid() || g.closestHit.IsValid() || g.anyHit.IsValid() ||
                g.intersection.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "RayGen/Miss/Callable group requires shader only (C-49)");
            }
            r = checkSh(g.shader, g.type);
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
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Procedural hit group with intersection must use type=Intersection");
            }
            if (g.type == ShaderStage::Intersection && !g.intersection.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Intersection hit group requires intersection shader");
            }
            if (g.closestHit.IsValid()) {
                r = checkSh(g.closestHit, ShaderStage::ClosestHit);
                if (!r.ok()) return r;
            }
            if (g.anyHit.IsValid()) {
                r = checkSh(g.anyHit, ShaderStage::AnyHit);
                if (!r.ok()) return r;
            }
            if (g.intersection.IsValid()) {
                r = checkSh(g.intersection, ShaderStage::Intersection);
                if (!r.ok()) return r;
            }
        } else {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Invalid ShaderGroupDesc.type (AnyHit cannot be standalone)");
        }
    }

    if (!hasRayGen) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "RayTracingPipeline requires at least one RayGen group");
    }

    if (auto* pl = pipelineLayouts_.Get(desc.layout, id_)) {
        pl->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
    }
    for (auto sh : usedShaders) {
        if (auto* s = shaders_.Get(sh, id_)) {
            s->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    auto obj = std::make_unique<NullRayTracingPipelineObj>();
    obj->layout = desc.layout;
    obj->groups.assign(desc.groups.begin(), desc.groups.end());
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
Handle<Buffer> NullDevice::AllocateSbtBuffer(uint64_t sizeBytes) {
    auto obj = std::make_unique<NullBufferObj>();
    obj->info.size = sizeBytes;
    obj->info.usage = BufferUsage::CopySrc | BufferUsage::DeviceAddress;
    obj->info.memory = MemoryType::GpuOnly;
    obj->info.deviceAddress =
        nextDeviceAddress_.fetch_add(AlignUp64(sizeBytes, 256), std::memory_order_acq_rel);
    obj->debugName = "SbtInternalBuffer";
    if (sizeBytes <= 16ull * 1024ull * 1024ull) {
        obj->data.resize(static_cast<size_t>(sizeBytes), std::byte{0});
    }
    return buffers_.Allocate(id_, std::move(obj), false, false, true);
}

void NullDevice::ReleaseSbtBuffer(Handle<Buffer> h) {
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    (void)buffers_.MarkPendingDelete(h, id_, wms, wmCount, true);
}

Result NullDevice::CreateShaderBindingTable(const ShaderBindingTableDesc& desc,
                                            Handle<ShaderBindingTable>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.rayTracing && !caps_.rayQuery) {
        return Result::Failure(ErrorCode::Unsupported, "RayTracing/RayQuery unsupported by Caps");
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
        return Result::Failure(ErrorCode::Unsupported, "SBT total records exceed Caps.maxSbtRecords");
    }

    // 5.19 64 位布局计算
    constexpr uint64_t kHandleSize = 32;
    constexpr uint64_t kAlign = 64;
    constexpr uint64_t kMaxStride = 4096;
    uint64_t stride64 = AlignUp64(kHandleSize + desc.maxLocalDataSize, kAlign);
    if (stride64 > kMaxStride) {
        return Result::Failure(ErrorCode::Unsupported, "SBT record stride exceeds backend limit (4096B)");
    }

    auto obj = std::make_unique<NullShaderBindingTableObj>();
    obj->device = this;
    obj->pipeline = desc.pipeline;
    obj->counts[0] = desc.rayGenRecords;
    obj->counts[1] = desc.missRecords;
    obj->counts[2] = desc.hitRecords;
    obj->counts[3] = desc.callableRecords;
    obj->maxLocalDataSize = desc.maxLocalDataSize;
    obj->allowLocalDataUpdate = desc.allowLocalDataUpdate;

    uint64_t offset = 0;
    for (int i = 0; i < 4; ++i) {
        obj->regionOffsets[i] = offset;
        obj->strides[i] = static_cast<uint32_t>(stride64);
        offset += stride64 * obj->counts[i];
        obj->written[i].assign(obj->counts[i], false);
        obj->groupIndices[i].assign(obj->counts[i], 0);
        obj->localData[i].resize(obj->counts[i]);
    }
    obj->internalBuffer = AllocateSbtBuffer(std::max<uint64_t>(offset, 64));
    rt->sbtRefs.fetch_add(1, std::memory_order_acq_rel);
    out = sbts_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result NullShaderBindingTableObj::WriteRecord(const SbtRecord& rec) {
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
        return Result::Failure(ErrorCode::InvalidArgument, "SBT record groupIndex type mismatch (C-41)");
    }

    written[reg][rec.index] = true;
    groupIndices[reg][rec.index] = rec.groupIndex;
    localData[reg][rec.index].assign(rec.localData.begin(), rec.localData.end());
    return Result::Success();
}

Result NullShaderBindingTableObj::Build() {
    if (built) {
        return Result::Failure(ErrorCode::InvalidState, "SBT already built (C-41)");
    }
    for (uint32_t i = 0; i < counts[0]; ++i) {
        if (!written[0][i]) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "All RayGen records must be written before SBT Build");
        }
    }
    // 写入内部缓冲
    if (auto* buf = device->buffers_.Get(internalBuffer, device->GetId())) {
        for (int reg = 0; reg < 4; ++reg) {
            for (uint32_t i = 0; i < counts[reg]; ++i) {
                if (!written[reg][i]) continue;
                uint64_t off = regionOffsets[reg] + static_cast<uint64_t>(i) * strides[reg];
                if (off + 32 + localData[reg][i].size() <= buf->data.size()) {
                    uint32_t gid = groupIndices[reg][i];
                    std::memcpy(buf->data.data() + off, &gid, sizeof(gid));
                    if (!localData[reg][i].empty()) {
                        std::memcpy(buf->data.data() + off + 32, localData[reg][i].data(),
                                    localData[reg][i].size());
                    }
                }
            }
        }
    }
    built = true;
    return Result::Success();
}

Result NullShaderBindingTableObj::UpdateLocalData(SbtRegion region, uint32_t index,
                                                  std::span<const std::byte> data,
                                                  const SubmissionToken& readyAfter) {
    if (!allowLocalDataUpdate || !built) {
        return Result::Failure(ErrorCode::InvalidState,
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
        return Result::Failure(ErrorCode::InvalidState,
                               "SBT already submitted; UpdateLocalData requires completed readyAfter token");
    }

    localData[reg][index].assign(data.begin(), data.end());
    if (auto* buf = device->buffers_.Get(internalBuffer, device->GetId())) {
        uint64_t off = regionOffsets[reg] + static_cast<uint64_t>(index) * strides[reg] + 32;
        if (off + data.size() <= buf->data.size() && !data.empty()) {
            std::memcpy(buf->data.data() + off, data.data(), data.size());
        }
    }
    return Result::Success();
}

}  // namespace rhi::null_backend
