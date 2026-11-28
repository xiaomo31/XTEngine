#include "vk_internal.h"

#include <chrono>
#include <cstring>
#include <sstream>

namespace rhi::vulkan_backend {

// ============================================================================
// Shader / BindingLayout / PipelineLayout / BindingSet
// ============================================================================
Result VulkanDevice::CreateShader(const ShaderDesc& desc, Handle<Shader>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (desc.language == ShaderLanguage::Unknown) {
        return Result::Failure(ErrorCode::InvalidArgument, "ShaderDesc.language cannot be Unknown");
    }
    if (desc.language != ShaderLanguage::SPIRV) {
        return Result::Failure(ErrorCode::Unsupported, "Vulkan backend requires SPIR-V bytecode");
    }
    if (desc.bytecode.empty() || (desc.bytecode.size() % 4) != 0 || !desc.entryPoint ||
        desc.entryPoint[0] == '\0') {
        return Result::Failure(ErrorCode::ShaderCompileFailed,
                               "SPIR-V bytecode must be non-empty and 4-byte aligned");
    }

    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = desc.bytecode.size();
    smci.pCode = reinterpret_cast<const uint32_t*>(desc.bytecode.data());

    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateShaderModule(vkDev_, &smci, nullptr, &mod);
    if (vr != VK_SUCCESS) return Result::Failure(ErrorCode::ShaderCompileFailed, "vkCreateShaderModule failed");

    auto obj = std::make_unique<VkShaderObj>();
    obj->module = mod;
    obj->stage = desc.stage;
    obj->entryPoint = desc.entryPoint;
    out = shaders_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VulkanDevice::CreateBindingLayout(const BindingLayoutDesc& desc, Handle<BindingLayout>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    std::vector<VkDescriptorSetLayoutBinding> vkBindings;
    std::vector<VkSampler> immSamplers;
    vkBindings.reserve(desc.items.size());
    immSamplers.reserve(desc.items.size());

    for (const auto& item : desc.items) {
        if (item.type == BindingType::BindlessTable && !caps_.bindless) {
            return Result::Failure(ErrorCode::Unsupported, "BindlessTable unsupported");
        }
        if (item.type == BindingType::AccelerationStructure && !caps_.rayTracing) {
            return Result::Failure(ErrorCode::Unsupported, "AccelerationStructure unsupported");
        }
        VkDescriptorSetLayoutBinding b{};
        b.binding = item.binding;
        b.descriptorType = ToVkDescriptorType(item.type);
        b.descriptorCount = item.arrayCount;
        b.stageFlags = ToVkShaderStageFlags(item.stageMask, caps_);
        if (item.immutableSampler) {
            auto* s = samplers_.Get(item.sampler, id_);
            if (!s) return Result::Failure(ErrorCode::InvalidArgument, "Invalid immutableSampler");
            immSamplers.push_back(s->sampler);
            b.pImmutableSamplers = &immSamplers.back();
        }
        vkBindings.push_back(b);
    }

    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = static_cast<uint32_t>(vkBindings.size());
    dslci.pBindings = vkBindings.data();

    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateDescriptorSetLayout(vkDev_, &dslci, nullptr, &dsl);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateDescriptorSetLayout");

    auto obj = std::make_unique<VkBindingLayoutObj>();
    obj->layout = dsl;
    obj->items.assign(desc.items.begin(), desc.items.end());
    out = bindingLayouts_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VulkanDevice::CreatePipelineLayout(const PipelineLayoutDesc& desc, Handle<PipelineLayout>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if ((desc.pushConstantSize % 4) != 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "pushConstantSize must be 4-byte aligned");
    }
    if (desc.pushConstantSize > caps_.maxPushConstantSize) {
        return Result::Failure(ErrorCode::Unsupported, "pushConstantSize exceeds Caps");
    }

    std::vector<VkDescriptorSetLayout> setLayouts;
    setLayouts.reserve(desc.bindingLayouts.size());
    for (auto blh : desc.bindingLayouts) {
        auto* bl = bindingLayouts_.Get(blh, id_);
        if (!bl) return Result::Failure(bindingLayouts_.Validate(blh, id_));
        setLayouts.push_back(bl->layout);
    }

    VkPushConstantRange pcr{};
    pcr.stageFlags = ToVkShaderStageFlags(ShaderStageFlags::None, caps_);
    pcr.offset = 0;
    pcr.size = desc.pushConstantSize;

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
    plci.pSetLayouts = setLayouts.data();
    if (desc.pushConstantSize > 0) {
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
    }

    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreatePipelineLayout(vkDev_, &plci, nullptr, &pl);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreatePipelineLayout");

    for (auto blh : desc.bindingLayouts) {
        if (auto* bl = bindingLayouts_.Get(blh, id_)) bl->refCount.fetch_add(1);
    }

    auto obj = std::make_unique<VkPipelineLayoutObj>();
    obj->layout = pl;
    obj->bindingLayouts.assign(desc.bindingLayouts.begin(), desc.bindingLayouts.end());
    obj->pushConstantSize = desc.pushConstantSize;
    obj->pushConstantStages = pcr.stageFlags;
    out = pipelineLayouts_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VulkanDevice::CreateBindingSet(const BindingSetDesc& desc, Handle<BindingSet>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    auto* layout = bindingLayouts_.Get(desc.layout, id_);
    if (!layout) return Result::Failure(bindingLayouts_.Validate(desc.layout, id_));

    // 先做全量句柄与槽位校验，避免无效参数污染描述符池
    for (const auto& item : desc.items) {
        const BindingLayoutItem* li = nullptr;
        for (const auto& candidate : layout->items) {
            if (candidate.binding == item.binding) {
                li = &candidate;
                break;
            }
        }
        if (!li) {
            return Result::Failure(ErrorCode::ValidationFailed, "BindingItem not in BindingLayout");
        }
        if (li->type == BindingType::UniformBuffer ||
            li->type == BindingType::ReadOnlyStorageBuffer ||
            li->type == BindingType::StorageBuffer) {
            if (!buffers_.Get(item.buffer, id_)) {
                return Result::Failure(ErrorCode::InvalidHandle, "Invalid buffer in BindingSet");
            }
        } else {
            if (item.textureView.IsValid() && !textureViews_.Get(item.textureView, id_)) {
                return Result::Failure(ErrorCode::InvalidHandle, "Invalid textureView");
            }
            if (item.sampler.IsValid() && !samplers_.Get(item.sampler, id_)) {
                return Result::Failure(ErrorCode::InvalidHandle, "Invalid sampler");
            }
        }
    }

    auto createPoolChunk = [&](uint32_t minSets) -> std::shared_ptr<VkDescriptorPoolChunk> {
        const uint32_t maxSets = std::max<uint32_t>(64u, minSets);
        uint32_t maxArrayScale = 4u;
        for (const auto& li : layout->items) {
            maxArrayScale = std::max<uint32_t>(maxArrayScale, li.arrayCount);
        }
        const uint32_t perTypeCount = maxSets * maxArrayScale;
        VkDescriptorPoolSize poolSizes[] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, perTypeCount},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, perTypeCount},
            {VK_DESCRIPTOR_TYPE_SAMPLER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, perTypeCount},
        };
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = maxSets;
        dpci.poolSizeCount = static_cast<uint32_t>(sizeof(poolSizes) / sizeof(poolSizes[0]));
        dpci.pPoolSizes = poolSizes;

        VkDescriptorPool rawPool = VK_NULL_HANDLE;
        if (dp_.vkCreateDescriptorPool(vkDev_, &dpci, nullptr, &rawPool) != VK_SUCCESS) {
            return nullptr;
        }
        descPoolCount_.fetch_add(1, std::memory_order_relaxed);
        auto chunk = std::make_shared<VkDescriptorPoolChunk>();
        chunk->vkDev = vkDev_;
        chunk->destroyFn = dp_.vkDestroyDescriptorPool;
        chunk->pool = rawPool;
        return chunk;
    };

    std::shared_ptr<VkDescriptorPoolChunk> chosenChunk;
    VkDescriptorSet dset = VK_NULL_HANDLE;
    {
        std::lock_guard<std::mutex> lock(descPoolMutex_);
        if (!activeDescPool_) {
            activeDescPool_ = createPoolChunk(64u);
            if (!activeDescPool_) {
                return Result::Failure(ErrorCode::OutOfMemory, "vkCreateDescriptorPool failed");
            }
        }

        VkDescriptorSetAllocateInfo dsai{};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = activeDescPool_->pool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &layout->layout;
        VkResult vr = dp_.vkAllocateDescriptorSets(vkDev_, &dsai, &dset);
        if (vr != VK_SUCCESS) {
            // 当前池耗尽或碎片化：轮转新建描述符池，旧池随存活 BindingSet 水位延迟释放
            activeDescPool_ = createPoolChunk(64u);
            if (!activeDescPool_) {
                return Result::Failure(ErrorCode::OutOfMemory,
                                       "vkCreateDescriptorPool(rotation) failed");
            }
            dsai.descriptorPool = activeDescPool_->pool;
            vr = dp_.vkAllocateDescriptorSets(vkDev_, &dsai, &dset);
            if (vr != VK_SUCCESS) {
                return VkResultToRhi(vr, "vkAllocateDescriptorSets");
            }
        }
        chosenChunk = activeDescPool_;
    }

    std::vector<VkDescriptorBufferInfo> bufInfos;
    std::vector<VkDescriptorImageInfo> imgInfos;
    std::vector<VkWriteDescriptorSet> writes;
    bufInfos.reserve(desc.items.size());
    imgInfos.reserve(desc.items.size());
    writes.reserve(desc.items.size());

    for (const auto& item : desc.items) {
        const BindingLayoutItem* li = nullptr;
        for (const auto& candidate : layout->items) {
            if (candidate.binding == item.binding) {
                li = &candidate;
                break;
            }
        }
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = dset;
        w.dstBinding = item.binding;
        w.dstArrayElement = item.arrayElement;
        w.descriptorCount = 1;
        w.descriptorType = ToVkDescriptorType(li->type);

        if (li->type == BindingType::UniformBuffer ||
            li->type == BindingType::ReadOnlyStorageBuffer ||
            li->type == BindingType::StorageBuffer) {
            auto* b = buffers_.Get(item.buffer, id_);
            uint64_t sz = (item.size == 0) ? VK_WHOLE_SIZE : item.size;
            bufInfos.push_back({b->buffer, item.offset, sz});
            w.pBufferInfo = &bufInfos.back();
        } else {
            VkDescriptorImageInfo ii{};
            if (item.textureView.IsValid()) {
                auto* tv = textureViews_.Get(item.textureView, id_);
                ii.imageView = tv->view;
                ii.imageLayout = (li->type == BindingType::StorageTexture)
                                     ? VK_IMAGE_LAYOUT_GENERAL
                                     : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            if (item.sampler.IsValid()) {
                auto* s = samplers_.Get(item.sampler, id_);
                ii.sampler = s->sampler;
            }
            imgInfos.push_back(ii);
            w.pImageInfo = &imgInfos.back();
        }
        writes.push_back(w);
    }

    if (!writes.empty()) {
        dp_.vkUpdateDescriptorSets(vkDev_, static_cast<uint32_t>(writes.size()), writes.data(), 0,
                                   nullptr);
    }

    layout->refCount.fetch_add(1);
    auto obj = std::make_unique<VkBindingSetObj>();
    obj->poolChunk = std::move(chosenChunk);
    obj->set = dset;
    obj->layout = desc.layout;
    obj->items.assign(desc.items.begin(), desc.items.end());
    out = bindingSets_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// Pipeline (Graphics Dynamic Rendering + Compute + Async + Cache Persistence)
// ============================================================================
static std::string BuildVkPipelineKey(const PipelineDesc& d) {
    std::ostringstream oss;
    oss << static_cast<uint32_t>(d.type) << "|" << d.vertexShader.index << ":" << d.vertexShader.generation
        << "|" << d.fragmentShader.index << ":" << d.fragmentShader.generation << "|"
        << d.computeShader.index << ":" << d.computeShader.generation << "|" << d.layout.index << ":"
        << d.layout.generation << "|" << static_cast<uint32_t>(d.topology) << "|"
        << static_cast<uint32_t>(d.rasterizer.polygonMode) << ":"
        << static_cast<uint32_t>(d.rasterizer.cullMode) << ":"
        << static_cast<uint32_t>(d.rasterizer.frontFace) << ":"
        << d.rasterizer.depthClampEnable << ":" << d.rasterizer.depthBiasConstant << ":"
        << d.rasterizer.depthBiasSlope << ":" << d.rasterizer.lineWidth << "|"
        << d.depthStencil.depthTest << ":" << d.depthStencil.depthWrite << ":"
        << static_cast<uint32_t>(d.depthStencil.depthCompare) << ":"
        << d.depthStencil.stencilEnable << "|"
        << d.blend.alphaToCoverage << "|"
        << static_cast<uint32_t>(d.depthFormat) << ":" << d.sampleCount;
    for (Format f : d.renderTargetFormats) oss << "," << static_cast<uint32_t>(f);
    for (const auto& bt : d.blend.targets) {
        oss << "|B:" << bt.blendEnable << ":" << static_cast<uint32_t>(bt.srcColor) << ":"
            << static_cast<uint32_t>(bt.dstColor) << ":" << static_cast<uint32_t>(bt.colorOp) << ":"
            << static_cast<uint32_t>(bt.srcAlpha) << ":" << static_cast<uint32_t>(bt.dstAlpha) << ":"
            << static_cast<uint32_t>(bt.alphaOp) << ":" << static_cast<uint32_t>(bt.writeMask);
    }
    for (const auto& vb : d.vertexInput.bindings) {
        oss << "|VB:" << vb.binding << ":" << vb.stride << ":" << vb.perInstance << ":"
            << vb.instanceStepRate;
    }
    for (const auto& va : d.vertexInput.attributes) {
        oss << "|VA:" << va.location << ":" << va.binding << ":"
            << static_cast<uint32_t>(va.format) << ":" << va.offset;
    }
    return oss.str();
}

void VulkanDevice::ReleasePipelineEntryRefs(VkPipelineObj& obj) {
    if (obj.refsReleased || !obj.entry) return;
    obj.refsReleased = true;
    auto& e = *obj.entry;
    if (e.refCount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        e.cancelled.store(true, std::memory_order_release);
        if (auto* pl = pipelineLayouts_.Get(e.layout, id_)) pl->pipelineRefs.fetch_sub(1);
        for (auto sh : e.shaders) {
            if (auto* s = shaders_.Get(sh, id_)) s->pipelineRefs.fetch_sub(1);
        }
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        if (e.pipeline && vkDev_) {
            dp_.vkDestroyPipeline(vkDev_, e.pipeline, nullptr);
            e.pipeline = VK_NULL_HANDLE;
        }
        auto it = pipelineCache_.find(e.key);
        if (it != pipelineCache_.end() && it->second.get() == &e) pipelineCache_.erase(it);
    }
}

Result VulkanDevice::CreatePipelineInternal(const PipelineDesc& desc, bool async,
                                            Handle<Pipeline>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    auto* pl = pipelineLayouts_.Get(desc.layout, id_);
    if (!pl) return Result::Failure(pipelineLayouts_.Validate(desc.layout, id_));
    if (desc.type == PipelineType::Mesh && !caps_.meshShader) {
        return Result::Failure(ErrorCode::Unsupported, "Mesh pipelines unsupported");
    }

    std::string key = BuildVkPipelineKey(desc);
    {
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        anyPipelineCreated_ = true;
        auto it = pipelineCache_.find(key);
        if (it != pipelineCache_.end()) {
            it->second->refCount.fetch_add(1);
            auto obj = std::make_unique<VkPipelineObj>();
            obj->entry = it->second;
            out = pipelines_.Allocate(id_, std::move(obj));
            if (statsEnabled_) {
                statCacheHits_.fetch_add(1, std::memory_order_relaxed);
                statLivePipelines_.fetch_add(1, std::memory_order_relaxed);
            }
            return Result::Success();
        }
    }

    auto entry = std::make_shared<VkPipelineCacheEntry>();
    entry->key = key;
    entry->type = desc.type;
    entry->layout = desc.layout;
    entry->refCount.store(1);

    VkPipeline builtPipeline = VK_NULL_HANDLE;
    if (desc.type == PipelineType::Compute) {
        auto* cs = shaders_.Get(desc.computeShader, id_);
        if (!cs || cs->stage != ShaderStage::Compute) {
            return Result::Failure(ErrorCode::InvalidArgument, "Invalid computeShader");
        }
        entry->shaders.push_back(desc.computeShader);

        VkComputePipelineCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = cs->module;
        cpci.stage.pName = cs->entryPoint.c_str();
        cpci.layout = pl->layout;

        VkResult vr = dp_.vkCreateComputePipelines(vkDev_, vkPipelineCache_, 1, &cpci, nullptr,
                                                   &builtPipeline);
        if (vr != VK_SUCCESS) {
            return Result::Failure(ErrorCode::ShaderCompileFailed, "vkCreateComputePipelines failed");
        }
    } else {
        auto* vs = shaders_.Get(desc.vertexShader, id_);
        if (!vs || vs->stage != ShaderStage::Vertex) {
            return Result::Failure(ErrorCode::InvalidArgument, "Invalid vertexShader");
        }
        entry->shaders.push_back(desc.vertexShader);
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                          VK_SHADER_STAGE_VERTEX_BIT, vs->module, vs->entryPoint.c_str(), nullptr});
        if (desc.fragmentShader.IsValid()) {
            auto* fs = shaders_.Get(desc.fragmentShader, id_);
            if (!fs || fs->stage != ShaderStage::Fragment) {
                return Result::Failure(ErrorCode::InvalidArgument, "Invalid fragmentShader");
            }
            entry->shaders.push_back(desc.fragmentShader);
            stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                              VK_SHADER_STAGE_FRAGMENT_BIT, fs->module, fs->entryPoint.c_str(),
                              nullptr});
        }

        std::vector<VkVertexInputBindingDescription> vbs;
        for (const auto& b : desc.vertexInput.bindings) {
            vbs.push_back({b.binding, b.stride,
                           b.perInstance ? VK_VERTEX_INPUT_RATE_INSTANCE
                                         : VK_VERTEX_INPUT_RATE_VERTEX});
        }
        std::vector<VkVertexInputAttributeDescription> vas;
        for (const auto& a : desc.vertexInput.attributes) {
            vas.push_back({a.location, a.binding, ToVkFormat(a.format), a.offset});
        }
        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vi.vertexBindingDescriptionCount = static_cast<uint32_t>(vbs.size());
        vi.pVertexBindingDescriptions = vbs.data();
        vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(vas.size());
        vi.pVertexAttributeDescriptions = vas.data();

        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = ToVkTopology(desc.topology);

        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1;
        vp.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.depthClampEnable = desc.rasterizer.depthClampEnable ? VK_TRUE : VK_FALSE;
        rs.polygonMode = ToVkPolygonMode(desc.rasterizer.polygonMode);
        rs.cullMode = ToVkCullMode(desc.rasterizer.cullMode);
        rs.frontFace = ToVkFrontFace(desc.rasterizer.frontFace);
        rs.depthBiasConstantFactor = desc.rasterizer.depthBiasConstant;
        rs.depthBiasSlopeFactor = desc.rasterizer.depthBiasSlope;
        rs.lineWidth = desc.rasterizer.lineWidth;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(desc.sampleCount);
        ms.alphaToCoverageEnable = desc.blend.alphaToCoverage ? VK_TRUE : VK_FALSE;

        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable = desc.depthStencil.depthTest ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = desc.depthStencil.depthWrite ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = ToVkCompareOp(desc.depthStencil.depthCompare);
        ds.stencilTestEnable = desc.depthStencil.stencilEnable ? VK_TRUE : VK_FALSE;
        ds.minDepthBounds = 0.0f;
        ds.maxDepthBounds = 1.0f;

        std::vector<VkFormat> colorFmts;
        std::vector<VkPipelineColorBlendAttachmentState> blendAtts;
        for (size_t i = 0; i < desc.renderTargetFormats.size(); ++i) {
            colorFmts.push_back(ToVkFormat(desc.renderTargetFormats[i]));
            BlendTargetState bt{};
            if (!desc.blend.targets.empty()) {
                bt = desc.blend.targets[std::min(i, desc.blend.targets.size() - 1)];
            }
            blendAtts.push_back({bt.blendEnable ? VK_TRUE : VK_FALSE, ToVkBlendFactor(bt.srcColor),
                                 ToVkBlendFactor(bt.dstColor), ToVkBlendOp(bt.colorOp),
                                 ToVkBlendFactor(bt.srcAlpha), ToVkBlendFactor(bt.dstAlpha),
                                 ToVkBlendOp(bt.alphaOp), bt.writeMask});
        }
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = static_cast<uint32_t>(blendAtts.size());
        cb.pAttachments = blendAtts.data();

        VkDynamicState dynStates[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                       VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                       VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo dyn{};
        dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn.dynamicStateCount = 4;
        dyn.pDynamicStates = dynStates;

        VkPipelineRenderingCreateInfo rci{};
        rci.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        rci.colorAttachmentCount = static_cast<uint32_t>(colorFmts.size());
        rci.pColorAttachmentFormats = colorFmts.data();
        rci.depthAttachmentFormat = ToVkFormat(desc.depthFormat);
        FormatInfo dfi = GetStaticFormatInfo(desc.depthFormat, TextureAspect::All);
        if (dfi.stencil) rci.stencilAttachmentFormat = rci.depthAttachmentFormat;

        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.pNext = &rci;
        gpci.stageCount = static_cast<uint32_t>(stages.size());
        gpci.pStages = stages.data();
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vp;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pDepthStencilState = &ds;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dyn;
        gpci.layout = pl->layout;

        VkResult vr = dp_.vkCreateGraphicsPipelines(vkDev_, vkPipelineCache_, 1, &gpci, nullptr,
                                                    &builtPipeline);
        if (vr != VK_SUCCESS) {
            std::ostringstream errOss;
            errOss << "vkCreateGraphicsPipelines failed (VkResult=" << static_cast<int32_t>(vr)
                   << ", dynamicRendering=" << (caps_.dynamicRendering ? "true" : "false")
                   << ", apiVersion=" << caps_.apiVersion
                   << ", colorAttachments=" << colorFmts.size()
                   << ", fmt0=" << (colorFmts.empty() ? 0 : static_cast<uint32_t>(colorFmts[0]))
                   << ")";
            return Result::Failure(ErrorCode::ShaderCompileFailed, errOss.str());
        }
    }

    entry->pipeline = builtPipeline;
    entry->status.store(PipelineStatus::Ready, std::memory_order_release);
    pl->pipelineRefs.fetch_add(1);
    for (auto sh : entry->shaders) {
        if (auto* s = shaders_.Get(sh, id_)) s->pipelineRefs.fetch_add(1);
    }
    {
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        pipelineCache_[key] = entry;
    }

    auto obj = std::make_unique<VkPipelineObj>();
    obj->entry = entry;
    out = pipelines_.Allocate(id_, std::move(obj));
    if (statsEnabled_) {
        statCompiles_.fetch_add(1, std::memory_order_relaxed);
        statLivePipelines_.fetch_add(1, std::memory_order_relaxed);
    }
    (void)async;
    return Result::Success();
}

Result VulkanDevice::CreatePipeline(const PipelineDesc& desc, Handle<Pipeline>& out) {
    return CreatePipelineInternal(desc, false, out);
}

Result VulkanDevice::CreatePipelineAsync(const PipelineDesc& desc, Handle<Pipeline>& out) {
    return CreatePipelineInternal(desc, true, out);
}

PipelineStatus VulkanDevice::GetPipelineStatus(Handle<Pipeline> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return PipelineStatus::Invalid;
    auto* p = pipelines_.Get(h, id_);
    return (p && p->entry) ? p->entry->status.load(std::memory_order_acquire)
                           : PipelineStatus::Invalid;
}

Result VulkanDevice::WaitPipelineReady(Handle<Pipeline> h, uint64_t timeoutNs) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (timeoutNs == UINT64_MAX) {
        return Result::Failure(ErrorCode::InvalidArgument, "WaitPipelineReady forbids UINT64_MAX");
    }
    ErrorCode ec = pipelines_.Validate(h, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* p = pipelines_.Get(h, id_);
    auto st = p->entry->status.load(std::memory_order_acquire);
    if (st == PipelineStatus::Ready) return Result::Success();
    if (st == PipelineStatus::Failed) return Result::Failure(ErrorCode::ShaderCompileFailed);
    return Result::Success();
}

// ============================================================================
// 5.14 VkPipelineCache 持久化（附带魔数 + apiVersion + 校验和）
// ============================================================================
namespace {
constexpr uint32_t kVkCacheMagic = 0x564B5043u;  // 'VKPC'
struct VkCacheEnvelope {
    uint32_t magic = kVkCacheMagic;
    uint32_t apiVersion = 0;
    uint32_t checksum = 0;
    uint32_t payloadSize = 0;
};
}  // namespace

Result VulkanDevice::GetPipelineCacheBlob(std::vector<std::byte>& out) const {
    out.clear();
    Result r = CheckUsable();
    if (!r.ok()) return r;
    size_t sz = 0;
    VkResult vr = dp_.vkGetPipelineCacheData(vkDev_, vkPipelineCache_, &sz, nullptr);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkGetPipelineCacheData(size)");
    std::vector<std::byte> raw(sz);
    if (sz > 0) {
        vr = dp_.vkGetPipelineCacheData(vkDev_, vkPipelineCache_, &sz, raw.data());
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkGetPipelineCacheData");
    }

    VkCacheEnvelope env{};
    env.apiVersion = caps_.apiVersion;
    env.payloadSize = static_cast<uint32_t>(raw.size());
    uint32_t sum = 0;
    for (std::byte b : raw) sum = sum * 131u + static_cast<uint8_t>(b);
    env.checksum = sum;

    out.resize(sizeof(VkCacheEnvelope) + raw.size());
    std::memcpy(out.data(), &env, sizeof(env));
    if (!raw.empty()) std::memcpy(out.data() + sizeof(env), raw.data(), raw.size());
    return Result::Success();
}

Result VulkanDevice::SetPipelineCacheBlob(std::span<const std::byte> blob) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
    if (anyPipelineCreated_) {
        return Result::Failure(ErrorCode::InvalidState,
                               "SetPipelineCacheBlob must be called before creating any pipeline");
    }
    if (blob.size() < sizeof(VkCacheEnvelope)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Pipeline cache blob truncated");
    }
    VkCacheEnvelope env{};
    std::memcpy(&env, blob.data(), sizeof(env));
    if (env.magic != kVkCacheMagic || env.apiVersion != caps_.apiVersion ||
        sizeof(env) + env.payloadSize != blob.size()) {
        return Result::Failure(ErrorCode::InvalidArgument, "Pipeline cache blob header invalid");
    }
    const std::byte* payload = blob.data() + sizeof(env);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < env.payloadSize; ++i) sum = sum * 131u + static_cast<uint8_t>(payload[i]);
    if (sum != env.checksum) {
        return Result::Failure(ErrorCode::InvalidArgument, "Pipeline cache blob checksum mismatch");
    }

    VkPipelineCacheCreateInfo pcci{};
    pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    pcci.initialDataSize = env.payloadSize;
    pcci.pInitialData = payload;
    VkPipelineCache newCache = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreatePipelineCache(vkDev_, &pcci, nullptr, &newCache);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreatePipelineCache(blob)");
    if (vkPipelineCache_) dp_.vkDestroyPipelineCache(vkDev_, vkPipelineCache_, nullptr);
    vkPipelineCache_ = newCache;
    return Result::Success();
}

}  // namespace rhi::vulkan_backend
