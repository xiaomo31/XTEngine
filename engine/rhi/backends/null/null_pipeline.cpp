#include "null_internal.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>
#include <thread>

namespace rhi::null_backend {

// ============================================================================
// 4.8 Shader
// ============================================================================
Result NullDevice::CreateShader(const ShaderDesc& desc, Handle<Shader>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    if (desc.language == ShaderLanguage::Unknown) {
        return Result::Failure(ErrorCode::InvalidArgument, "ShaderDesc.language cannot be Unknown");
    }
    if (desc.language != caps_.shaderLanguage) {
        return Result::Failure(ErrorCode::Unsupported, "ShaderDesc.language mismatches Caps.shaderLanguage");
    }
    if (desc.bytecode.empty() || !desc.entryPoint || desc.entryPoint[0] == '\0') {
        return Result::Failure(ErrorCode::ShaderCompileFailed, "Shader bytecode or entryPoint empty");
    }
    // 约定：Null 后端中字节码前缀 "FAIL" 触发模拟编译失败（供 T-14 等负例测试）
    if (desc.bytecode.size() >= 4 &&
        std::memcmp(desc.bytecode.data(), "FAIL", 4) == 0) {
        return Result::Failure(ErrorCode::ShaderCompileFailed,
                               "Simulated shader compilation failure");
    }

    auto obj = std::make_unique<NullShaderObj>();
    obj->stage = desc.stage;
    obj->language = desc.language;
    obj->bytecode.assign(desc.bytecode.begin(), desc.bytecode.end());
    obj->entryPoint = desc.entryPoint;
    if (desc.debugName) obj->debugName = desc.debugName;
    if (desc.stage == ShaderStage::Compute || desc.stage == ShaderStage::Mesh ||
        desc.stage == ShaderStage::Task) {
        obj->reflection.workgroupSize[0] = 8;
        obj->reflection.workgroupSize[1] = 8;
        obj->reflection.workgroupSize[2] = 1;
        // 可选字节码编码 "WG:<x>,<y>,<z>" 用于测试超限 workgroupSize
        if (desc.bytecode.size() > 3 && std::memcmp(desc.bytecode.data(), "WG:", 3) == 0) {
            std::string s(reinterpret_cast<const char*>(desc.bytecode.data() + 3),
                          desc.bytecode.size() - 3);
            uint32_t wx = 8, wy = 8, wz = 1;
            if (std::sscanf(s.c_str(), "%u,%u,%u", &wx, &wy, &wz) == 3) {
                obj->reflection.workgroupSize[0] = wx;
                obj->reflection.workgroupSize[1] = wy;
                obj->reflection.workgroupSize[2] = wz;
            }
        }
    }
    out = shaders_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 4.7 BindingLayout / PipelineLayout / BindingSet
// ============================================================================
Result NullDevice::CreateBindingLayout(const BindingLayoutDesc& desc, Handle<BindingLayout>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    bool hasBindless = false;
    uint32_t bindlessBase = 0;
    uint32_t expandedSlots = 0;
    std::set<uint32_t> seenBindings;
    std::vector<Handle<Sampler>> immutableSamplers;

    for (const auto& item : desc.items) {
        if (!seenBindings.insert(item.binding).second) {
            return Result::Failure(ErrorCode::InvalidArgument, "Duplicate binding index in BindingLayout");
        }
        // 显式指定未启用阶段位校验（Q-112）
        if (item.stageMask != ShaderStageFlags::None &&
            item.stageMask != ShaderStageFlags::AllGraphics) {
            if (HasAny(item.stageMask, ShaderStageFlags::Compute) && !caps_.computeShader) {
                return Result::Failure(ErrorCode::Unsupported, "Compute stage unsupported");
            }
            if (HasAny(item.stageMask, ShaderStageFlags::Mesh) && !caps_.meshShader) {
                return Result::Failure(ErrorCode::Unsupported, "Mesh stage unsupported");
            }
            if (HasAny(item.stageMask, ShaderStageFlags::Task) && !caps_.taskShader) {
                return Result::Failure(ErrorCode::Unsupported, "Task stage unsupported");
            }
            if (HasAny(item.stageMask, ShaderStageFlags::AllRayTracing) && !caps_.rayTracing) {
                return Result::Failure(ErrorCode::Unsupported, "RayTracing stage unsupported");
            }
        }

        if (item.type == BindingType::BindlessTable) {
            if (!caps_.bindless) {
                return Result::Failure(ErrorCode::Unsupported, "BindlessTable requires Caps.bindless");
            }
            if (item.arrayCount != 0) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "BindlessTable requires arrayCount == 0");
            }
            if (desc.items.size() != 1) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "BindlessTable must be sole item in dedicated BindingLayout (C-50)");
            }
            hasBindless = true;
            bindlessBase = item.binding;
            expandedSlots += 4;
        } else {
            if (item.arrayCount == 0) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Non-BindlessTable binding requires arrayCount >= 1");
            }
            expandedSlots += 1;
        }

        if (item.type == BindingType::AccelerationStructure) {
            if (!caps_.rayTracing && !caps_.rayQuery) {
                return Result::Failure(
                    ErrorCode::Unsupported,
                    "AccelerationStructure binding requires Caps.rayTracing or Caps.rayQuery");
            }
            if (item.stageMask == ShaderStageFlags::None) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "AccelerationStructure stageMask cannot be None");
            }
            ShaderStageFlags allowed = ShaderStageFlags::AllRayTracing | ShaderStageFlags::Compute;
            if (HasAny(item.stageMask, ~allowed)) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "AccelerationStructure stageMask only allows AllRayTracing|Compute");
            }
            if (HasAny(item.stageMask, ShaderStageFlags::Compute) && !caps_.rayQuery) {
                return Result::Failure(ErrorCode::Unsupported,
                                       "Compute AccelerationStructure binding requires Caps.rayQuery");
            }
        }

        if (item.immutableSampler) {
            if (item.type != BindingType::Sampler &&
                item.type != BindingType::CombinedTextureSampler) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "immutableSampler only allowed on Sampler/CombinedTextureSampler");
            }
            if (samplers_.Validate(item.sampler, id_) != ErrorCode::Ok) {
                return Result::Failure(ErrorCode::InvalidArgument, "Invalid immutableSampler handle");
            }
            immutableSamplers.push_back(item.sampler);
        }
    }

    if (caps_.maxBindingsPerSet != kUnlimited && expandedSlots > caps_.maxBindingsPerSet) {
        return Result::Failure(ErrorCode::Unsupported,
                               "BindingLayout slots exceed Caps.maxBindingsPerSet");
    }

    for (auto sh : immutableSamplers) {
        if (auto* s = samplers_.Get(sh, id_)) {
            s->immutableLayoutRefs.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    auto obj = std::make_unique<NullBindingLayoutObj>();
    obj->items.assign(desc.items.begin(), desc.items.end());
    obj->isBindlessLayout = hasBindless;
    obj->bindlessBase = bindlessBase;
    if (desc.debugName) obj->debugName = desc.debugName;
    out = bindingLayouts_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result NullDevice::CreatePipelineLayout(const PipelineLayoutDesc& desc, Handle<PipelineLayout>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    if (caps_.maxBindingSets != kUnlimited && desc.bindingLayouts.size() > caps_.maxBindingSets) {
        return Result::Failure(ErrorCode::Unsupported,
                               "PipelineLayout bindingLayouts exceed Caps.maxBindingSets");
    }
    if ((desc.pushConstantSize % 4) != 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "pushConstantSize must be 4-byte aligned");
    }
    if (caps_.maxPushConstantSize != kUnlimited && desc.pushConstantSize > caps_.maxPushConstantSize) {
        return Result::Failure(ErrorCode::Unsupported,
                               "pushConstantSize exceeds Caps.maxPushConstantSize");
    }
    for (auto bl : desc.bindingLayouts) {
        ErrorCode ec = bindingLayouts_.Validate(bl, id_);
        if (ec != ErrorCode::Ok) return Result::Failure(ec);
    }
    for (auto bl : desc.bindingLayouts) {
        if (auto* blObj = bindingLayouts_.Get(bl, id_)) {
            blObj->refCount.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    auto obj = std::make_unique<NullPipelineLayoutObj>();
    obj->bindingLayouts.assign(desc.bindingLayouts.begin(), desc.bindingLayouts.end());
    obj->pushConstantSize = desc.pushConstantSize;
    if (desc.debugName) obj->debugName = desc.debugName;
    out = pipelineLayouts_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result NullDevice::CreateBindingSet(const BindingSetDesc& desc, Handle<BindingSet>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    ErrorCode lec = bindingLayouts_.Validate(desc.layout, id_);
    if (lec != ErrorCode::Ok) return Result::Failure(lec);
    NullBindingLayoutObj* layout = bindingLayouts_.Get(desc.layout, id_);

    if (layout->isBindlessLayout) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Cannot create BindingSet for dedicated BindlessTable layout (Q-51)");
    }

    // 建立期望槽位集合 (binding, arrayElement) -> layoutItem
    std::map<std::pair<uint32_t, uint32_t>, const BindingLayoutItem*> expected;
    for (const auto& li : layout->items) {
        for (uint32_t el = 0; el < li.arrayCount; ++el) {
            expected[{li.binding, el}] = &li;
        }
    }

    std::set<std::pair<uint32_t, uint32_t>> provided;
    for (const auto& item : desc.items) {
        auto key = std::make_pair(item.binding, item.arrayElement);
        if (!provided.insert(key).second) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Duplicate (binding, arrayElement) in BindingSetDesc (Q-97)");
        }
        auto it = expected.find(key);
        if (it == expected.end()) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "BindingItem does not match BindingLayout");
        }
        const BindingLayoutItem& li = *it->second;
        switch (li.type) {
            case BindingType::UniformBuffer: {
                if (item.bufferView.IsValid()) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "UniformBuffer cannot use bufferView");
                }
                ErrorCode bec = buffers_.Validate(item.buffer, id_);
                if (bec != ErrorCode::Ok) return Result::Failure(bec);
                auto* b = buffers_.Get(item.buffer, id_);
                if (!Has(b->info.usage, BufferUsage::Uniform)) {
                    return Result::Failure(ErrorCode::ValidationFailed,
                                           "Buffer missing Uniform usage");
                }
                if (item.offset >= b->info.size) {
                    return Result::Failure(ErrorCode::InvalidArgument, "Uniform offset out of bounds");
                }
                uint64_t sz = (item.size == 0) ? (b->info.size - item.offset) : item.size;
                if (sz == 0 || item.offset + sz > b->info.size ||
                    (item.offset % caps_.minUniformBufferOffsetAlignment) != 0) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "UniformBuffer range or alignment invalid");
                }
                if (caps_.maxUniformBufferRange != kUnlimited && sz > caps_.maxUniformBufferRange) {
                    return Result::Failure(ErrorCode::Unsupported, "UniformBuffer range exceeds Caps");
                }
                break;
            }
            case BindingType::ReadOnlyStorageBuffer:
            case BindingType::StorageBuffer: {
                bool writable = (li.type == BindingType::StorageBuffer);
                if (item.bufferView.IsValid()) {
                    ErrorCode bvec = bufferViews_.Validate(item.bufferView, id_);
                    if (bvec != ErrorCode::Ok) return Result::Failure(bvec);
                    auto* bv = bufferViews_.Get(item.bufferView, id_);
                    auto* b = buffers_.Get(bv->buffer, id_);
                    if (!b) return Result::Failure(ErrorCode::StaleHandle);
                    if (writable && b->info.memory == MemoryType::Upload) {
                        return Result::Failure(ErrorCode::ValidationFailed,
                                               "Upload buffer cannot bind as writable StorageBuffer");
                    }
                    if (writable && bv->format != Format::Undefined &&
                        !Has(QueryFormatSupport(bv->format), FormatSupport::Storage)) {
                        return Result::Failure(ErrorCode::Unsupported,
                                               "Texel BufferView format lacks Storage support");
                    }
                } else {
                    ErrorCode bec = buffers_.Validate(item.buffer, id_);
                    if (bec != ErrorCode::Ok) return Result::Failure(bec);
                    auto* b = buffers_.Get(item.buffer, id_);
                    if (!Has(b->info.usage, BufferUsage::Storage)) {
                        return Result::Failure(ErrorCode::ValidationFailed,
                                               "Buffer missing Storage usage");
                    }
                    if (writable && b->info.memory == MemoryType::Upload) {
                        return Result::Failure(ErrorCode::ValidationFailed,
                                               "Upload buffer cannot bind as writable StorageBuffer");
                    }
                    if (item.offset >= b->info.size) {
                        return Result::Failure(ErrorCode::InvalidArgument, "Storage offset out of bounds");
                    }
                    uint64_t sz = (item.size == 0) ? (b->info.size - item.offset) : item.size;
                    if (sz == 0 || (sz % 4) != 0 || item.offset + sz > b->info.size ||
                        (item.offset % caps_.minStorageBufferOffsetAlignment) != 0) {
                        return Result::Failure(ErrorCode::InvalidArgument,
                                               "StorageBuffer range or alignment invalid (Q-128)");
                    }
                    if (caps_.maxStorageBufferRange != kUnlimited && sz > caps_.maxStorageBufferRange) {
                        return Result::Failure(ErrorCode::Unsupported,
                                               "StorageBuffer range exceeds Caps");
                    }
                }
                break;
            }
            case BindingType::SampledTexture:
            case BindingType::CombinedTextureSampler: {
                ErrorCode tvec = textureViews_.Validate(item.textureView, id_);
                if (tvec != ErrorCode::Ok) return Result::Failure(tvec);
                auto* tv = textureViews_.Get(item.textureView, id_);
                auto* tex = textures_.Get(tv->texture, id_);
                if (!tex || !Has(tex->info.usage, TextureUsage::Sampled)) {
                    return Result::Failure(ErrorCode::ValidationFailed,
                                           "Texture missing Sampled usage");
                }
                FormatInfo fi = GetStaticFormatInfo(tv->format, TextureAspect::All);
                if (fi.depth && fi.stencil && tv->aspect == TextureAspect::All) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Combined depth/stencil sampled view forbids TextureAspect::All (C-54)");
                }
                if (li.type == BindingType::CombinedTextureSampler && !li.immutableSampler) {
                    ErrorCode sec = samplers_.Validate(item.sampler, id_);
                    if (sec != ErrorCode::Ok) return Result::Failure(sec);
                }
                break;
            }
            case BindingType::StorageTexture: {
                ErrorCode tvec = textureViews_.Validate(item.textureView, id_);
                if (tvec != ErrorCode::Ok) return Result::Failure(tvec);
                auto* tv = textureViews_.Get(item.textureView, id_);
                auto* tex = textures_.Get(tv->texture, id_);
                if (!tex || !Has(tex->info.usage, TextureUsage::Storage) ||
                    tex->info.sampleCount != 1 || tv->mipCount != 1 ||
                    tv->viewType == TextureViewType::Cube ||
                    tv->viewType == TextureViewType::CubeArray ||
                    !Has(QueryFormatSupport(tv->format), FormatSupport::Storage)) {
                    return Result::Failure(ErrorCode::ValidationFailed,
                                           "Invalid StorageTexture view/format/sampleCount (Q-139)");
                }
                break;
            }
            case BindingType::Sampler: {
                if (!li.immutableSampler) {
                    ErrorCode sec = samplers_.Validate(item.sampler, id_);
                    if (sec != ErrorCode::Ok) return Result::Failure(sec);
                }
                break;
            }
            case BindingType::AccelerationStructure: {
                ErrorCode asec = accelStructs_.Validate(item.accelerationStructure, id_);
                if (asec != ErrorCode::Ok) return Result::Failure(asec);
                auto* asObj = accelStructs_.Get(item.accelerationStructure, id_);
                if (asObj->type != AccelerationStructureType::TopLevel) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "BindingType::AccelerationStructure only allows TopLevel AS");
                }
                break;
            }
            case BindingType::BindlessTable:
                return Result::Failure(ErrorCode::InvalidArgument);
        }
    }

    if (provided.size() != expected.size()) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "BindingSet missing required bindings from BindingLayout");
    }

    layout->refCount.fetch_add(1, std::memory_order_acq_rel);
    auto obj = std::make_unique<NullBindingSetObj>();
    obj->layout = desc.layout;
    obj->items.assign(desc.items.begin(), desc.items.end());
    if (desc.debugName) obj->debugName = desc.debugName;
    out = bindingSets_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 4.8 & 5.6 & 5.13 Pipeline（同步/异步/缓存键/持久化）
// ============================================================================
static std::string BuildPipelineCacheKey(const PipelineDesc& d) {
    std::ostringstream oss;
    oss << static_cast<uint32_t>(d.type) << "|"
        << d.vertexShader.deviceId << ":" << d.vertexShader.index << ":" << d.vertexShader.generation << "|"
        << d.fragmentShader.deviceId << ":" << d.fragmentShader.index << ":" << d.fragmentShader.generation << "|"
        << d.computeShader.deviceId << ":" << d.computeShader.index << ":" << d.computeShader.generation << "|"
        << d.meshShader.deviceId << ":" << d.meshShader.index << ":" << d.meshShader.generation << "|"
        << d.taskShader.deviceId << ":" << d.taskShader.index << ":" << d.taskShader.generation << "|"
        << d.layout.deviceId << ":" << d.layout.index << ":" << d.layout.generation << "|"
        << static_cast<uint32_t>(d.topology) << "|"
        << static_cast<uint32_t>(d.rasterizer.cullMode) << ":"
        << static_cast<uint32_t>(d.rasterizer.polygonMode) << ":"
        << static_cast<uint32_t>(d.rasterizer.frontFace) << ":"
        << d.rasterizer.depthClampEnable << ":" << d.rasterizer.lineWidth << "|"
        << d.depthStencil.depthTest << ":" << d.depthStencil.depthWrite << ":"
        << static_cast<uint32_t>(d.depthStencil.depthCompare) << ":"
        << d.depthStencil.stencilEnable << "|"
        << d.blend.alphaToCoverage << "|"
        << static_cast<uint32_t>(d.depthFormat) << ":" << d.sampleCount << "|";
    for (Format f : d.renderTargetFormats) oss << static_cast<uint32_t>(f) << ",";
    for (const auto& bt : d.blend.targets) {
        oss << "B:" << bt.blendEnable << ":" << static_cast<uint32_t>(bt.srcColor) << ":"
            << static_cast<uint32_t>(bt.dstColor) << ":" << static_cast<uint32_t>(bt.colorOp) << ":"
            << static_cast<uint32_t>(bt.srcAlpha) << ":" << static_cast<uint32_t>(bt.dstAlpha) << ":"
            << static_cast<uint32_t>(bt.alphaOp) << ":" << static_cast<uint32_t>(bt.writeMask) << ";";
    }
    for (const auto& vb : d.vertexInput.bindings) {
        oss << "VB:" << vb.binding << ":" << vb.stride << ":" << vb.perInstance << ":"
            << vb.instanceStepRate << ";";
    }
    for (const auto& va : d.vertexInput.attributes) {
        oss << "VA:" << va.location << ":" << va.binding << ":"
            << static_cast<uint32_t>(va.format) << ":" << va.offset << ";";
    }
    return oss.str();
}

Result NullDevice::CreatePipelineInternal(const PipelineDesc& desc, bool async,
                                          Handle<Pipeline>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (async && !caps_.asyncPipelineCompile) {
        return Result::Failure(ErrorCode::Unsupported, "Async pipeline compilation unsupported");
    }

    // 校验 layout
    ErrorCode lec = pipelineLayouts_.Validate(desc.layout, id_);
    if (lec != ErrorCode::Ok) return Result::Failure(lec);

    std::vector<Handle<Shader>> usedShaders;
    auto checkShader = [&](Handle<Shader> sh, ShaderStage expectedStage) -> Result {
        ErrorCode ec = shaders_.Validate(sh, id_);
        if (ec != ErrorCode::Ok) return Result::Failure(ec);
        auto* s = shaders_.Get(sh, id_);
        if (s->stage != expectedStage) {
            return Result::Failure(ErrorCode::InvalidArgument, "Shader stage mismatch in PipelineDesc");
        }
        usedShaders.push_back(sh);
        return Result::Success();
    };

    if (desc.type == PipelineType::Compute) {
        if (!caps_.computeShader) {
            return Result::Failure(ErrorCode::Unsupported, "Compute pipelines unsupported by Caps (Q-155)");
        }
        if (desc.vertexShader.IsValid() || desc.fragmentShader.IsValid() ||
            desc.meshShader.IsValid() || desc.taskShader.IsValid()) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Compute pipeline cannot set non-compute shaders");
        }
        r = checkShader(desc.computeShader, ShaderStage::Compute);
        if (!r.ok()) return r;
        auto* cs = shaders_.Get(desc.computeShader, id_);
        for (int i = 0; i < 3; ++i) {
            if (cs->reflection.workgroupSize[i] > caps_.maxComputeWorkgroupSize[i]) {
                return Result::Failure(ErrorCode::Unsupported,
                                       "Compute workgroupSize exceeds Caps.maxComputeWorkgroupSize");
            }
        }
    } else {
        // Graphics 或 Mesh
        if (desc.computeShader.IsValid()) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Graphics/Mesh pipeline cannot set computeShader");
        }
        if (desc.type == PipelineType::Graphics) {
            if (desc.meshShader.IsValid() || desc.taskShader.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Graphics pipeline cannot set mesh/task shaders");
            }
            r = checkShader(desc.vertexShader, ShaderStage::Vertex);
            if (!r.ok()) return r;
        } else {
            // Mesh
            if (!caps_.meshShader) {
                return Result::Failure(ErrorCode::Unsupported, "Mesh pipelines unsupported by Caps");
            }
            if (desc.vertexShader.IsValid()) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "Mesh pipeline cannot set vertexShader");
            }
            r = checkShader(desc.meshShader, ShaderStage::Mesh);
            if (!r.ok()) return r;
            auto* ms = shaders_.Get(desc.meshShader, id_);
            for (int i = 0; i < 3; ++i) {
                if (ms->reflection.workgroupSize[i] > caps_.maxMeshWorkgroupSize[i]) {
                    return Result::Failure(ErrorCode::Unsupported,
                                           "Mesh workgroupSize exceeds Caps.maxMeshWorkgroupSize (Q-136)");
                }
            }
            if (desc.taskShader.IsValid()) {
                if (!caps_.taskShader) {
                    return Result::Failure(ErrorCode::Unsupported, "Task shader unsupported by Caps");
                }
                r = checkShader(desc.taskShader, ShaderStage::Task);
                if (!r.ok()) return r;
                auto* ts = shaders_.Get(desc.taskShader, id_);
                for (int i = 0; i < 3; ++i) {
                    if (ts->reflection.workgroupSize[i] > caps_.maxMeshWorkgroupSize[i]) {
                        return Result::Failure(ErrorCode::Unsupported,
                                               "Task workgroupSize exceeds Caps.maxMeshWorkgroupSize");
                    }
                }
            }
        }

        // 附件格式与深度/模板校验（4.8 & Q-96）
        if (desc.renderTargetFormats.empty() && desc.depthFormat == Format::Undefined) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Graphics/Mesh pipeline needs at least one color or depth format");
        }
        if (desc.renderTargetFormats.size() > caps_.maxColorAttachments) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "renderTargetFormats exceeds Caps.maxColorAttachments");
        }
        if (!desc.renderTargetFormats.empty()) {
            r = checkShader(desc.fragmentShader, ShaderStage::Fragment);
            if (!r.ok()) return r;
        } else if (desc.fragmentShader.IsValid()) {
            r = checkShader(desc.fragmentShader, ShaderStage::Fragment);
            if (!r.ok()) return r;
        }

        for (Format cf : desc.renderTargetFormats) {
            if (!Has(QueryFormatSupport(cf), FormatSupport::ColorAttachment)) {
                return Result::Failure(ErrorCode::Unsupported, "Unsupported color attachment format");
            }
        }
        if (desc.depthFormat != Format::Undefined) {
            if (!Has(QueryFormatSupport(desc.depthFormat), FormatSupport::DepthStencil)) {
                return Result::Failure(ErrorCode::Unsupported, "Unsupported depthFormat");
            }
            FormatInfo dfi = GetStaticFormatInfo(desc.depthFormat, TextureAspect::All);
            if (!dfi.stencil && desc.depthStencil.stencilEnable) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "stencilEnable=true requires format with stencil plane (Q-96)");
            }
        } else {
            if (desc.depthStencil.depthTest || desc.depthStencil.depthWrite ||
                desc.depthStencil.stencilEnable) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "depthFormat==Undefined forbids depth/stencil test or write (Q-96)");
            }
        }

        if (!IsPowerOfTwo(desc.sampleCount)) {
            return Result::Failure(ErrorCode::InvalidArgument, "Pipeline sampleCount not power of two");
        }
        uint32_t sbit = SampleCountToBit(desc.sampleCount);
        if (sbit == 0 || (caps_.supportedSampleCounts & sbit) == 0) {
            return Result::Failure(ErrorCode::Unsupported, "Pipeline sampleCount unsupported");
        }

        // 光栅化能力校验
        if (desc.rasterizer.polygonMode == PolygonMode::Line && !caps_.wireframe) {
            return Result::Failure(ErrorCode::Unsupported, "PolygonMode::Line requires Caps.wireframe");
        }
        if (desc.rasterizer.polygonMode == PolygonMode::Point && !caps_.pointFillMode) {
            return Result::Failure(ErrorCode::Unsupported, "PolygonMode::Point requires Caps.pointFillMode");
        }
        if (desc.rasterizer.depthClampEnable && !caps_.depthClamp) {
            return Result::Failure(ErrorCode::Unsupported, "depthClampEnable requires Caps.depthClamp");
        }
        if (desc.rasterizer.lineWidth != 1.0f && !caps_.wideLines) {
            return Result::Failure(ErrorCode::Unsupported, "lineWidth != 1.0f requires Caps.wideLines");
        }

        // VertexInputLayout 校验（仅 Graphics，4.8 & Q-119 & Q-148）
        if (desc.type == PipelineType::Graphics) {
            if (desc.vertexInput.bindings.size() > caps_.maxVertexBuffers) {
                return Result::Failure(ErrorCode::Unsupported,
                                       "VertexInput bindings exceed Caps.maxVertexBuffers");
            }
            std::map<uint32_t, uint32_t> bindingStrides;
            for (const auto& vb : desc.vertexInput.bindings) {
                if (vb.stride == 0) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "VertexBinding.stride must be > 0 (Q-119)");
                }
                if (vb.stride > caps_.maxVertexInputStride) {
                    return Result::Failure(ErrorCode::Unsupported,
                                           "VertexBinding.stride exceeds Caps.maxVertexInputStride");
                }
                if (vb.binding >= caps_.maxVertexBuffers ||
                    !bindingStrides.emplace(vb.binding, vb.stride).second) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Invalid or duplicate VertexBinding slot");
                }
                if (vb.perInstance) {
                    if (vb.instanceStepRate == 0) {
                        return Result::Failure(ErrorCode::InvalidArgument,
                                               "instanceStepRate must be >= 1");
                    }
                    if (vb.instanceStepRate != 1 && !caps_.vertexAttributeDivisor) {
                        return Result::Failure(ErrorCode::Unsupported,
                                               "instanceStepRate != 1 requires Caps.vertexAttributeDivisor");
                    }
                }
            }
            std::set<uint32_t> seenLocs;
            for (const auto& va : desc.vertexInput.attributes) {
                if (!seenLocs.insert(va.location).second) {
                    return Result::Failure(ErrorCode::InvalidArgument, "Duplicate VertexAttribute location");
                }
                auto bit = bindingStrides.find(va.binding);
                if (bit == bindingStrides.end()) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "VertexAttribute references unknown binding");
                }
                FormatInfo afi = GetStaticFormatInfo(va.format, TextureAspect::All);
                if (afi.compressed || afi.depth || afi.stencil || afi.srgb || afi.bytesPerBlock == 0 ||
                    va.offset + afi.bytesPerBlock > bit->second) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Invalid VertexAttribute format or offset > stride (Q-148)");
                }
            }
        }
    }

    std::string key = BuildPipelineCacheKey(desc);
    std::shared_ptr<NullPipelineCacheEntry> entry;
    bool cacheHit = false;
    {
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        anyPipelineCreated_ = true;
        auto it = pipelineCache_.find(key);
        if (it != pipelineCache_.end()) {
            entry = it->second;
            entry->refCount.fetch_add(1, std::memory_order_acq_rel);
            cacheHit = true;
        } else {
            entry = std::make_shared<NullPipelineCacheEntry>();
            entry->key = key;
            entry->type = desc.type;
            entry->layout = desc.layout;
            entry->shaders = usedShaders;
            entry->renderTargetFormats.assign(desc.renderTargetFormats.begin(),
                                              desc.renderTargetFormats.end());
            entry->depthFormat = desc.depthFormat;
            entry->sampleCount = desc.sampleCount;
            entry->depthWrite = desc.depthStencil.depthWrite;
            auto faceWrites = [](const StencilFaceState& f) {
                return f.writeMask != 0 &&
                       (f.failOp != StencilOp::Keep || f.depthFailOp != StencilOp::Keep ||
                        f.passOp != StencilOp::Keep);
            };
            entry->stencilWrite = desc.depthStencil.stencilEnable &&
                                  (faceWrites(desc.depthStencil.front) ||
                                   faceWrites(desc.depthStencil.back));
            entry->refCount.store(1, std::memory_order_release);

            if (auto* pl = pipelineLayouts_.Get(desc.layout, id_)) {
                pl->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
            }
            for (auto sh : usedShaders) {
                if (auto* s = shaders_.Get(sh, id_)) {
                    s->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
                }
            }

            if (async) {
                entry->status.store(PipelineStatus::Compiling, std::memory_order_release);
                bool failAsync = (desc.debugName && std::string(desc.debugName) == "ASYNC_FAIL");
                std::weak_ptr<NullPipelineCacheEntry> weakEntry = entry;
                entry->asyncFuture = std::async(std::launch::async, [this, weakEntry, failAsync]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    auto e = weakEntry.lock();
                    if (!e || e->cancelled.load(std::memory_order_acquire)) return;
                    if (failAsync) {
                        e->status.store(PipelineStatus::Failed, std::memory_order_release);
                        if (statsEnabled_) statFailedCompiles_.fetch_add(1, std::memory_order_relaxed);
                        debugLayer_.ReportMessage(Severity::Error, "pipeline",
                                                  "Async pipeline compilation failed");
                    } else {
                        e->status.store(PipelineStatus::Ready, std::memory_order_release);
                    }
                    e->waitCv.notify_all();
                });
            } else {
                entry->status.store(PipelineStatus::Ready, std::memory_order_release);
            }
            pipelineCache_[key] = entry;
            warmedCacheKeys_.insert(key);
        }
    }

    // 同步接口遇到相同描述的 Compiling 条目必须等待完成（4.2 & 5.13）
    if (!async && entry->status.load(std::memory_order_acquire) == PipelineStatus::Compiling) {
        std::unique_lock<std::mutex> lk(entry->waitMutex);
        bool done = entry->waitCv.wait_for(lk, std::chrono::seconds(5), [&] {
            return entry->status.load(std::memory_order_acquire) != PipelineStatus::Compiling;
        });
        if (!done) {
            return Result::Failure(ErrorCode::Timeout, "Sync CreatePipeline timed out waiting async");
        }
        if (entry->status.load(std::memory_order_acquire) == PipelineStatus::Failed) {
            return Result::Failure(ErrorCode::ShaderCompileFailed, "Pipeline compilation failed");
        }
    }

    auto obj = std::make_unique<NullPipelineObj>();
    obj->entry = entry;
    if (desc.debugName) obj->debugName = desc.debugName;
    out = pipelines_.Allocate(id_, std::move(obj));

    if (statsEnabled_) {
        statLivePipelines_.fetch_add(1, std::memory_order_relaxed);
        if (cacheHit) {
            statCacheHits_.fetch_add(1, std::memory_order_relaxed);
        } else {
            statCompiles_.fetch_add(1, std::memory_order_relaxed);
            if (async) statAsyncCompiles_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return Result::Success();
}

Result NullDevice::CreatePipeline(const PipelineDesc& desc, Handle<Pipeline>& out) {
    return CreatePipelineInternal(desc, false, out);
}

Result NullDevice::CreatePipelineAsync(const PipelineDesc& desc, Handle<Pipeline>& out) {
    return CreatePipelineInternal(desc, true, out);
}

PipelineStatus NullDevice::GetPipelineStatus(Handle<Pipeline> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return PipelineStatus::Invalid;
    auto* p = pipelines_.Get(h, id_);
    if (!p || !p->entry) return PipelineStatus::Invalid;
    return p->entry->status.load(std::memory_order_acquire);
}

Result NullDevice::WaitPipelineReady(Handle<Pipeline> h, uint64_t timeoutNs) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (timeoutNs == UINT64_MAX) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "WaitPipelineReady forbids UINT64_MAX (Q-92)");
    }
    ErrorCode ec = pipelines_.Validate(h, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* p = pipelines_.Get(h, id_);
    auto& e = *p->entry;

    auto st = e.status.load(std::memory_order_acquire);
    if (st == PipelineStatus::Ready) return Result::Success();
    if (st == PipelineStatus::Failed) {
        return Result::Failure(ErrorCode::ShaderCompileFailed, "Async pipeline compilation failed");
    }

    std::unique_lock<std::mutex> lk(e.waitMutex);
    bool done = e.waitCv.wait_for(lk, std::chrono::nanoseconds(timeoutNs), [&] {
        return e.status.load(std::memory_order_acquire) != PipelineStatus::Compiling;
    });
    if (!done) return Result::Failure(ErrorCode::Timeout, "WaitPipelineReady timed out");
    st = e.status.load(std::memory_order_acquire);
    if (st == PipelineStatus::Failed) {
        return Result::Failure(ErrorCode::ShaderCompileFailed, "Async pipeline compilation failed");
    }
    return Result::Success();
}

// ============================================================================
// 5.14 管线缓存持久化
// ============================================================================
namespace {
constexpr uint32_t kPipelineCacheMagic = 0x52484943u;  // 'RHIC'
struct PipelineCacheHeader {
    uint32_t magic = kPipelineCacheMagic;
    uint32_t apiVersion = 0;
    uint32_t entryCount = 0;
    uint32_t checksum = 0;
};
}  // namespace

Result NullDevice::GetPipelineCacheBlob(std::vector<std::byte>& out) const {
    out.clear();
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.pipelineCachePersistence) {
        return Result::Failure(ErrorCode::Unsupported, "Pipeline cache persistence unsupported");
    }
    std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
    std::string body;
    for (const auto& k : warmedCacheKeys_) {
        body += k;
        body += '\n';
    }
    PipelineCacheHeader hdr{};
    hdr.apiVersion = caps_.apiVersion;
    hdr.entryCount = static_cast<uint32_t>(warmedCacheKeys_.size());
    uint32_t sum = 0;
    for (char c : body) sum = sum * 131u + static_cast<uint8_t>(c);
    hdr.checksum = sum;

    out.resize(sizeof(PipelineCacheHeader) + body.size());
    std::memcpy(out.data(), &hdr, sizeof(PipelineCacheHeader));
    if (!body.empty()) {
        std::memcpy(out.data() + sizeof(PipelineCacheHeader), body.data(), body.size());
    }
    return Result::Success();
}

Result NullDevice::SetPipelineCacheBlob(std::span<const std::byte> blob) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.pipelineCachePersistence) {
        return Result::Failure(ErrorCode::Unsupported, "Pipeline cache persistence unsupported");
    }
    std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
    if (anyPipelineCreated_) {
        return Result::Failure(ErrorCode::InvalidState,
                               "SetPipelineCacheBlob must be called before creating any pipeline");
    }
    if (blob.size() < sizeof(PipelineCacheHeader)) {
        debugLayer_.ReportMessage(Severity::Warning, "cache", "Pipeline cache blob truncated");
        return Result::Failure(ErrorCode::InvalidArgument, "Pipeline cache blob truncated");
    }
    PipelineCacheHeader hdr{};
    std::memcpy(&hdr, blob.data(), sizeof(PipelineCacheHeader));
    if (hdr.magic != kPipelineCacheMagic || hdr.apiVersion != caps_.apiVersion) {
        debugLayer_.ReportMessage(Severity::Warning, "cache",
                                  "Pipeline cache blob magic/version mismatch");
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Pipeline cache blob magic or apiVersion mismatch");
    }
    size_t bodySize = blob.size() - sizeof(PipelineCacheHeader);
    std::string body(reinterpret_cast<const char*>(blob.data() + sizeof(PipelineCacheHeader)),
                     bodySize);
    uint32_t sum = 0;
    for (char c : body) sum = sum * 131u + static_cast<uint8_t>(c);
    if (sum != hdr.checksum) {
        debugLayer_.ReportMessage(Severity::Warning, "cache", "Pipeline cache blob checksum mismatch");
        return Result::Failure(ErrorCode::InvalidArgument, "Pipeline cache blob corrupted");
    }
    std::istringstream iss(body);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty()) warmedCacheKeys_.insert(line);
    }
    return Result::Success();
}

}  // namespace rhi::null_backend
