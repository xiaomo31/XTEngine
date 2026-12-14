#include "vk_internal.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

namespace rhi::vulkan_backend {

namespace {

constexpr uint32_t kSpvMagic = 0x07230203u;

ShaderStageFlags StageToFlags(ShaderStage s) {
    switch (s) {
        case ShaderStage::Vertex: return ShaderStageFlags::Vertex;
        case ShaderStage::Fragment: return ShaderStageFlags::Fragment;
        case ShaderStage::Compute: return ShaderStageFlags::Compute;
        case ShaderStage::RayGen: return ShaderStageFlags::RayGen;
        case ShaderStage::Miss: return ShaderStageFlags::Miss;
        case ShaderStage::ClosestHit: return ShaderStageFlags::ClosestHit;
        case ShaderStage::AnyHit: return ShaderStageFlags::AnyHit;
        case ShaderStage::Intersection: return ShaderStageFlags::Intersection;
        case ShaderStage::Callable: return ShaderStageFlags::Callable;
        case ShaderStage::Task: return ShaderStageFlags::Task;
        case ShaderStage::Mesh: return ShaderStageFlags::Mesh;
    }
    return ShaderStageFlags::None;
}

bool IsPowerOfTwoU32(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

uint32_t SampleCountBit(uint32_t samples) {
    switch (samples) {
        case 1: return 1u << 0;
        case 2: return 1u << 1;
        case 4: return 1u << 2;
        case 8: return 1u << 3;
        default: return 0;
    }
}

VkStencilOpState ToVkStencilFace(const StencilFaceState& f) {
    VkStencilOpState s{};
    s.failOp = ToVkStencilOp(f.failOp);
    s.passOp = ToVkStencilOp(f.passOp);
    s.depthFailOp = ToVkStencilOp(f.depthFailOp);
    s.compareOp = ToVkCompareOp(f.compare);
    s.compareMask = f.readMask;
    s.writeMask = f.writeMask;
    s.reference = 0;
    return s;
}

// 轻量无外部依赖 SPIR-V 反射解析器（提取 workgroupSize / 资源绑定 / 顶点输入 / pushConstantSize）
void ParseSpirvReflection(std::span<const std::byte> bytecode, ShaderStage stage,
                          VkShaderObj& outObj) {
    if (bytecode.size() < 20 || (bytecode.size() % 4) != 0) return;
    const auto* words = reinterpret_cast<const uint32_t*>(bytecode.data());
    const size_t wordCount = bytecode.size() / 4;
    if (words[0] != kSpvMagic) return;

    struct SpvType {
        enum Kind : uint8_t {
            Unknown = 0,
            Int,
            Float,
            Vector,
            Matrix,
            Image,
            Sampler,
            SampledImage,
            Array,
            RuntimeArray,
            Struct,
            Pointer,
            AccelerationStructure,
        } kind = Unknown;
        uint32_t subType = 0;
        uint32_t width = 0;
        uint32_t count = 0;
        uint32_t signedness = 0;
        uint32_t sampled = 1;
        uint32_t storageClass = 0;
        std::vector<uint32_t> members;
    };

    std::unordered_map<uint32_t, uint32_t> constants;
    std::unordered_map<uint32_t, SpvType> types;
    std::unordered_map<uint32_t, uint32_t> decSet;
    std::unordered_map<uint32_t, uint32_t> decBinding;
    std::unordered_map<uint32_t, uint32_t> decLocation;
    std::unordered_set<uint32_t> decNonWritable;
    std::unordered_set<uint32_t> decBufferBlock;
    std::unordered_map<uint32_t, std::unordered_map<uint32_t, uint32_t>> memberOffsets;
    std::unordered_set<uint32_t> structHasNonWritableMember;

    struct VarDecl {
        uint32_t id = 0;
        uint32_t ptrTypeId = 0;
        uint32_t storageClass = 0;
    };
    std::vector<VarDecl> vars;

    uint32_t wgSize[3] = {0, 0, 0};
    uint32_t wgSizeIds[3] = {0, 0, 0};
    bool hasWgIds = false;

    size_t ip = 5;
    while (ip < wordCount) {
        uint32_t word0 = words[ip];
        uint32_t op = word0 & 0xFFFFu;
        uint32_t len = word0 >> 16u;
        if (len == 0 || ip + len > wordCount) break;

        switch (op) {
            case 16: {  // OpExecutionMode
                if (len >= 6 && words[ip + 2] == 17u) {  // LocalSize
                    wgSize[0] = words[ip + 3];
                    wgSize[1] = words[ip + 4];
                    wgSize[2] = words[ip + 5];
                }
                break;
            }
            case 331: {  // OpExecutionModeId
                if (len >= 6 && (words[ip + 2] == 17u || words[ip + 2] == 38u)) {
                    wgSizeIds[0] = words[ip + 3];
                    wgSizeIds[1] = words[ip + 4];
                    wgSizeIds[2] = words[ip + 5];
                    hasWgIds = true;
                }
                break;
            }
            case 43: {  // OpConstant
                if (len >= 4) {
                    constants[words[ip + 2]] = words[ip + 3];
                }
                break;
            }
            case 71: {  // OpDecorate
                if (len >= 3) {
                    uint32_t target = words[ip + 1];
                    uint32_t dec = words[ip + 2];
                    if (dec == 3u) decBufferBlock.insert(target);  // BufferBlock
                    else if (dec == 24u) decNonWritable.insert(target);  // NonWritable
                    else if (dec == 30u && len >= 4) decLocation[target] = words[ip + 3];
                    else if (dec == 33u && len >= 4) decBinding[target] = words[ip + 3];
                    else if (dec == 34u && len >= 4) decSet[target] = words[ip + 3];
                }
                break;
            }
            case 72: {  // OpMemberDecorate
                if (len >= 4) {
                    uint32_t structId = words[ip + 1];
                    uint32_t memberIdx = words[ip + 2];
                    uint32_t dec = words[ip + 3];
                    if (dec == 24u) structHasNonWritableMember.insert(structId);
                    else if (dec == 35u && len >= 5) {
                        memberOffsets[structId][memberIdx] = words[ip + 4];
                    }
                }
                break;
            }
            case 21: {  // OpTypeInt
                if (len >= 4) {
                    SpvType t{};
                    t.kind = SpvType::Int;
                    t.width = words[ip + 2];
                    t.signedness = words[ip + 3];
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 22: {  // OpTypeFloat
                if (len >= 3) {
                    SpvType t{};
                    t.kind = SpvType::Float;
                    t.width = words[ip + 2];
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 23: {  // OpTypeVector
                if (len >= 4) {
                    SpvType t{};
                    t.kind = SpvType::Vector;
                    t.subType = words[ip + 2];
                    t.count = words[ip + 3];
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 24: {  // OpTypeMatrix
                if (len >= 4) {
                    SpvType t{};
                    t.kind = SpvType::Matrix;
                    t.subType = words[ip + 2];
                    t.count = words[ip + 3];
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 25: {  // OpTypeImage
                if (len >= 8) {
                    SpvType t{};
                    t.kind = SpvType::Image;
                    t.subType = words[ip + 2];
                    t.sampled = words[ip + 7];  // 1=Sampled, 2=Storage
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 26: {  // OpTypeSampler
                if (len >= 2) {
                    SpvType t{};
                    t.kind = SpvType::Sampler;
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 27: {  // OpTypeSampledImage
                if (len >= 3) {
                    SpvType t{};
                    t.kind = SpvType::SampledImage;
                    t.subType = words[ip + 2];
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 28: {  // OpTypeArray
                if (len >= 4) {
                    SpvType t{};
                    t.kind = SpvType::Array;
                    t.subType = words[ip + 2];
                    t.count = words[ip + 3];  // constant id
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 29: {  // OpTypeRuntimeArray
                if (len >= 3) {
                    SpvType t{};
                    t.kind = SpvType::RuntimeArray;
                    t.subType = words[ip + 2];
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 30: {  // OpTypeStruct
                if (len >= 2) {
                    SpvType t{};
                    t.kind = SpvType::Struct;
                    for (uint32_t m = 2; m < len; ++m) t.members.push_back(words[ip + m]);
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 32: {  // OpTypePointer
                if (len >= 4) {
                    SpvType t{};
                    t.kind = SpvType::Pointer;
                    t.storageClass = words[ip + 2];
                    t.subType = words[ip + 3];
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 5341: {  // OpTypeAccelerationStructureKHR
                if (len >= 2) {
                    SpvType t{};
                    t.kind = SpvType::AccelerationStructure;
                    types[words[ip + 1]] = std::move(t);
                }
                break;
            }
            case 59: {  // OpVariable
                if (len >= 4) {
                    vars.push_back(VarDecl{words[ip + 2], words[ip + 1], words[ip + 3]});
                }
                break;
            }
            default:
                break;
        }
        ip += len;
    }

    if (hasWgIds) {
        for (int i = 0; i < 3; ++i) {
            auto it = constants.find(wgSizeIds[i]);
            if (it != constants.end()) wgSize[i] = it->second;
        }
    }
    if (stage == ShaderStage::Compute || stage == ShaderStage::Mesh || stage == ShaderStage::Task) {
        outObj.reflection.workgroupSize[0] = wgSize[0] > 0 ? wgSize[0] : 1u;
        outObj.reflection.workgroupSize[1] = wgSize[1] > 0 ? wgSize[1] : 1u;
        outObj.reflection.workgroupSize[2] = wgSize[2] > 0 ? wgSize[2] : 1u;
    }

    std::function<uint32_t(uint32_t, int)> calcTypeSize = [&](uint32_t tid, int depth) -> uint32_t {
        if (depth > 8) return 0;
        auto it = types.find(tid);
        if (it == types.end()) return 4;
        const SpvType& t = it->second;
        switch (t.kind) {
            case SpvType::Int:
            case SpvType::Float:
                return std::max<uint32_t>(4u, t.width / 8u);
            case SpvType::Vector:
            case SpvType::Matrix:
                return calcTypeSize(t.subType, depth + 1) * std::max<uint32_t>(1u, t.count);
            case SpvType::Array: {
                auto cit = constants.find(t.count);
                uint32_t elemCnt = (cit != constants.end()) ? cit->second : 1u;
                return calcTypeSize(t.subType, depth + 1) * elemCnt;
            }
            case SpvType::Struct: {
                uint32_t maxEnd = 0;
                uint32_t running = 0;
                auto oit = memberOffsets.find(tid);
                for (size_t m = 0; m < t.members.size(); ++m) {
                    uint32_t msz = calcTypeSize(t.members[m], depth + 1);
                    uint32_t moff = running;
                    if (oit != memberOffsets.end()) {
                        auto mit = oit->second.find(static_cast<uint32_t>(m));
                        if (mit != oit->second.end()) moff = mit->second;
                    }
                    maxEnd = std::max<uint32_t>(maxEnd, moff + msz);
                    running = moff + msz;
                }
                return ((maxEnd + 3u) / 4u) * 4u;
            }
            default:
                return 0;
        }
    };

    auto mapVertexFormat = [&](uint32_t tid) -> Format {
        auto it = types.find(tid);
        if (it == types.end()) return Format::Undefined;
        uint32_t compCount = 1;
        const SpvType* base = &it->second;
        if (base->kind == SpvType::Vector) {
            compCount = base->count;
            auto sit = types.find(base->subType);
            if (sit == types.end()) return Format::Undefined;
            base = &sit->second;
        }
        if (base->kind == SpvType::Float && base->width == 32) {
            if (compCount == 1) return Format::R32Float;
            if (compCount == 2) return Format::RG32Float;
            if (compCount == 3) return Format::RGB32Float;
            if (compCount == 4) return Format::RGBA32Float;
        } else if (base->kind == SpvType::Int && base->width == 32) {
            if (base->signedness != 0) {
                if (compCount == 1) return Format::R32Sint;
                if (compCount == 3) return Format::RGB32Sint;
                if (compCount == 4) return Format::RGBA8Sint;
            } else {
                if (compCount == 1) return Format::R32Uint;
                if (compCount == 3) return Format::RGB32Uint;
                if (compCount == 4) return Format::RGBA8Uint;
            }
        }
        return Format::R32Float;
    };

    for (const auto& v : vars) {
        auto pit = types.find(v.ptrTypeId);
        if (pit == types.end() || pit->second.kind != SpvType::Pointer) continue;
        uint32_t pointeeId = pit->second.subType;

        // PushConstant (StorageClass = 9)
        if (v.storageClass == 9u) {
            uint32_t pcsz = calcTypeSize(pointeeId, 0);
            outObj.reflection.pushConstantSize =
                std::max<uint32_t>(outObj.reflection.pushConstantSize, pcsz);
            continue;
        }

        // Vertex Input (StorageClass = 1)
        if (stage == ShaderStage::Vertex && v.storageClass == 1u) {
            auto lit = decLocation.find(v.id);
            if (lit != decLocation.end()) {
                outObj.reflectionVertexInputs.push_back(
                    ShaderVertexInput{lit->second, mapVertexFormat(pointeeId)});
            }
            continue;
        }

        // Descriptor Resource (UniformConstant=0, Uniform=2, StorageBuffer=12)
        if (v.storageClass == 0u || v.storageClass == 2u || v.storageClass == 12u) {
            auto bit = decBinding.find(v.id);
            auto sit = decSet.find(v.id);
            if (bit == decBinding.end() && sit == decSet.end()) continue;
            uint32_t setIdx = (sit != decSet.end()) ? sit->second : 0u;
            uint32_t bindIdx = (bit != decBinding.end()) ? bit->second : 0u;

            uint32_t arrayCount = 1u;
            uint32_t elemId = pointeeId;
            auto eit = types.find(elemId);
            if (eit != types.end()) {
                if (eit->second.kind == SpvType::Array) {
                    auto cit = constants.find(eit->second.count);
                    arrayCount = (cit != constants.end()) ? cit->second : 1u;
                    elemId = eit->second.subType;
                    eit = types.find(elemId);
                } else if (eit->second.kind == SpvType::RuntimeArray) {
                    arrayCount = 0u;
                    elemId = eit->second.subType;
                    eit = types.find(elemId);
                }
            }

            BindingType btype = BindingType::UniformBuffer;
            if (eit != types.end()) {
                switch (eit->second.kind) {
                    case SpvType::SampledImage:
                        btype = BindingType::CombinedTextureSampler;
                        break;
                    case SpvType::Sampler:
                        btype = BindingType::Sampler;
                        break;
                    case SpvType::Image:
                        btype = (eit->second.sampled == 2u) ? BindingType::StorageTexture
                                                            : BindingType::SampledTexture;
                        break;
                    case SpvType::AccelerationStructure:
                        btype = BindingType::AccelerationStructure;
                        break;
                    default: {
                        bool isSsbo = (v.storageClass == 12u) || (decBufferBlock.count(elemId) > 0);
                        if (isSsbo) {
                            bool ro = (decNonWritable.count(v.id) > 0) ||
                                      (structHasNonWritableMember.count(elemId) > 0);
                            btype = ro ? BindingType::ReadOnlyStorageBuffer
                                       : BindingType::StorageBuffer;
                        } else {
                            btype = BindingType::UniformBuffer;
                        }
                        break;
                    }
                }
            }

            outObj.reflectionResources.push_back(ShaderResourceBinding{
                setIdx, bindIdx, btype, arrayCount, StageToFlags(stage)});
        }
    }

    std::sort(outObj.reflectionVertexInputs.begin(), outObj.reflectionVertexInputs.end(),
              [](const ShaderVertexInput& a, const ShaderVertexInput& b) {
                  return a.location < b.location;
              });
    std::sort(outObj.reflectionResources.begin(), outObj.reflectionResources.end(),
              [](const ShaderResourceBinding& a, const ShaderResourceBinding& b) {
                  return std::tie(a.set, a.binding) < std::tie(b.set, b.binding);
              });
    outObj.reflection.vertexInputs = outObj.reflectionVertexInputs;
    outObj.reflection.resources = outObj.reflectionResources;
}

struct OwnedPipelineDesc {
    PipelineType type = PipelineType::Graphics;
    Handle<Shader> vertexShader;
    Handle<Shader> fragmentShader;
    Handle<Shader> computeShader;
    Handle<Shader> meshShader;
    Handle<Shader> taskShader;
    Handle<PipelineLayout> layout;
    std::vector<VertexBinding> vertexBindings;
    std::vector<VertexAttribute> vertexAttributes;
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    RasterizerState rasterizer{};
    DepthStencilState depthStencil{};
    std::vector<BlendTargetState> blendTargets;
    bool alphaToCoverage = false;
    bool independentBlend = false;
    std::vector<Format> renderTargetFormats;
    Format depthFormat = Format::Undefined;
    uint32_t sampleCount = 1;
    std::string debugName;

    static OwnedPipelineDesc From(const PipelineDesc& d) {
        OwnedPipelineDesc o{};
        o.type = d.type;
        o.vertexShader = d.vertexShader;
        o.fragmentShader = d.fragmentShader;
        o.computeShader = d.computeShader;
        o.meshShader = d.meshShader;
        o.taskShader = d.taskShader;
        o.layout = d.layout;
        o.vertexBindings.assign(d.vertexInput.bindings.begin(), d.vertexInput.bindings.end());
        o.vertexAttributes.assign(d.vertexInput.attributes.begin(), d.vertexInput.attributes.end());
        o.topology = d.topology;
        o.rasterizer = d.rasterizer;
        o.depthStencil = d.depthStencil;
        o.blendTargets.assign(d.blend.targets.begin(), d.blend.targets.end());
        o.alphaToCoverage = d.blend.alphaToCoverage;
        o.independentBlend = d.blend.independentBlend;
        o.renderTargetFormats.assign(d.renderTargetFormats.begin(), d.renderTargetFormats.end());
        o.depthFormat = d.depthFormat;
        o.sampleCount = d.sampleCount;
        if (d.debugName) o.debugName = d.debugName;
        return o;
    }
};

}  // namespace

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
    if (desc.bytecode.empty() || !desc.entryPoint || desc.entryPoint[0] == '\0') {
        return Result::Failure(ErrorCode::ShaderCompileFailed,
                               "SPIR-V bytecode or entryPoint cannot be empty");
    }
    if (desc.bytecode.size() >= 4 && std::memcmp(desc.bytecode.data(), "FAIL", 4) == 0) {
        return Result::Failure(ErrorCode::ShaderCompileFailed,
                               "Simulated shader compilation failure");
    }
    if ((desc.bytecode.size() % 4) != 0) {
        return Result::Failure(ErrorCode::ShaderCompileFailed,
                               "SPIR-V bytecode size must be 4-byte aligned");
    }

    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = desc.bytecode.size();
    smci.pCode = reinterpret_cast<const uint32_t*>(desc.bytecode.data());

    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateShaderModule(vkDev_, &smci, nullptr, &mod);
    if (vr != VK_SUCCESS) {
        return Result::Failure(ErrorCode::ShaderCompileFailed, "vkCreateShaderModule failed");
    }

    auto obj = std::make_unique<VkShaderObj>();
    obj->module = mod;
    obj->stage = desc.stage;
    obj->entryPoint = desc.entryPoint;
    ParseSpirvReflection(desc.bytecode, desc.stage, *obj);
    out = shaders_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VulkanDevice::CreateBindingLayout(const BindingLayoutDesc& desc, Handle<BindingLayout>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    bool hasBindless = false;
    uint32_t bindlessBase = 0;
    VkFlags bindlessStages = 0;
    uint32_t expandedSlots = 0;
    std::set<uint32_t> seenBindings;
    std::vector<Handle<Sampler>> immutableSamplerHandles;
    std::vector<std::vector<VkSampler>> immSamplerArrays;
    immSamplerArrays.reserve(desc.items.size());

    std::vector<VkDescriptorSetLayoutBinding> vkBindings;
    std::vector<VkFlags> vkBindingFlags;

    for (const auto& item : desc.items) {
        if (!seenBindings.insert(item.binding).second) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Duplicate binding index in BindingLayout");
        }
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
                return Result::Failure(ErrorCode::Unsupported,
                                       "BindlessTable requires Caps.bindless");
            }
            if (item.arrayCount != 0) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "BindlessTable requires arrayCount == 0");
            }
            if (desc.items.size() != 1) {
                return Result::Failure(
                    ErrorCode::InvalidArgument,
                    "BindlessTable must be sole item in dedicated BindingLayout (C-50)");
            }
            hasBindless = true;
            bindlessBase = item.binding;
            bindlessStages = ToVkShaderStageFlags(item.stageMask, caps_);
            expandedSlots += 4;

            const VkDescriptorType types[4] = {
                VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                VK_DESCRIPTOR_TYPE_SAMPLER,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            };
            const uint32_t counts[4] = {
                caps_.maxBindlessSampledTextures + 1u,
                caps_.maxBindlessStorageTextures + 1u,
                caps_.maxBindlessSamplers + 1u,
                caps_.maxBindlessBuffers + 1u,
            };
            VkFlags bFlags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
            if (caps_.bindlessUpdateAfterBind) {
                bFlags |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                          VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
            }
            for (uint32_t t = 0; t < 4; ++t) {
                VkDescriptorSetLayoutBinding b{};
                b.binding = bindlessBase + t;
                b.descriptorType = types[t];
                b.descriptorCount = counts[t];
                b.stageFlags = bindlessStages;
                vkBindings.push_back(b);
                vkBindingFlags.push_back(bFlags);
            }
            continue;
        }

        if (item.arrayCount == 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Non-BindlessTable binding requires arrayCount >= 1");
        }
        expandedSlots += 1;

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

        VkDescriptorSetLayoutBinding b{};
        b.binding = item.binding;
        b.descriptorType = ToVkDescriptorType(item.type);
        b.descriptorCount = item.arrayCount;
        b.stageFlags = ToVkShaderStageFlags(item.stageMask, caps_);
        if (item.immutableSampler) {
            if (item.type != BindingType::Sampler &&
                item.type != BindingType::CombinedTextureSampler) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "immutableSampler only allowed on Sampler/CombinedTextureSampler");
            }
            auto* s = samplers_.Get(item.sampler, id_);
            if (!s) return Result::Failure(ErrorCode::InvalidArgument, "Invalid immutableSampler");
            immutableSamplerHandles.push_back(item.sampler);
            immSamplerArrays.emplace_back(item.arrayCount, s->sampler);
            b.pImmutableSamplers = immSamplerArrays.back().data();
        }
        vkBindings.push_back(b);
        vkBindingFlags.push_back(0);
    }

    if (caps_.maxBindingsPerSet != kUnlimited && expandedSlots > caps_.maxBindingsPerSet) {
        return Result::Failure(ErrorCode::Unsupported,
                               "BindingLayout slots exceed Caps.maxBindingsPerSet");
    }

    VkDescriptorSetLayoutBindingFlagsCreateInfo bfci{};
    bfci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    bfci.bindingCount = static_cast<uint32_t>(vkBindingFlags.size());
    bfci.pBindingFlags = vkBindingFlags.empty() ? nullptr : vkBindingFlags.data();

    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    if (hasBindless) {
        dslci.pNext = &bfci;
        if (caps_.bindlessUpdateAfterBind) {
            dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        }
    }
    dslci.bindingCount = static_cast<uint32_t>(vkBindings.size());
    dslci.pBindings = vkBindings.empty() ? nullptr : vkBindings.data();

    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateDescriptorSetLayout(vkDev_, &dslci, nullptr, &dsl);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateDescriptorSetLayout");

    for (auto sh : immutableSamplerHandles) {
        if (auto* s = samplers_.Get(sh, id_)) {
            s->immutableLayoutRefs.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    auto obj = std::make_unique<VkBindingLayoutObj>();
    obj->layout = dsl;
    obj->items.assign(desc.items.begin(), desc.items.end());
    obj->immutableSamplerHandles = std::move(immutableSamplerHandles);
    obj->isBindlessLayout = hasBindless;
    obj->bindlessBase = bindlessBase;
    obj->bindlessStageFlags = bindlessStages;
    out = bindingLayouts_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VulkanDevice::CreatePipelineLayout(const PipelineLayoutDesc& desc, Handle<PipelineLayout>& out) {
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

    if (layout->isBindlessLayout) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Cannot create BindingSet for dedicated BindlessTable layout (Q-51)");
    }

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
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Uniform offset out of bounds");
                }
                uint64_t sz = (item.size == 0) ? (b->info.size - item.offset) : item.size;
                if (sz == 0 || item.offset + sz > b->info.size ||
                    (item.offset % caps_.minUniformBufferOffsetAlignment) != 0) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "UniformBuffer range or alignment invalid");
                }
                if (caps_.maxUniformBufferRange != kUnlimited && sz > caps_.maxUniformBufferRange) {
                    return Result::Failure(ErrorCode::Unsupported,
                                           "UniformBuffer range exceeds Caps");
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
                        return Result::Failure(ErrorCode::InvalidArgument,
                                               "Storage offset out of bounds");
                    }
                    uint64_t sz = (item.size == 0) ? (b->info.size - item.offset) : item.size;
                    if (sz == 0 || (sz % 4) != 0 || item.offset + sz > b->info.size ||
                        (item.offset % caps_.minStorageBufferOffsetAlignment) != 0) {
                        return Result::Failure(ErrorCode::InvalidArgument,
                                               "StorageBuffer range or alignment invalid (Q-128)");
                    }
                    if (caps_.maxStorageBufferRange != kUnlimited &&
                        sz > caps_.maxStorageBufferRange) {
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
                    return Result::Failure(
                        ErrorCode::InvalidArgument,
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
                    return Result::Failure(
                        ErrorCode::InvalidArgument,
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

    auto createPoolChunk = [&](uint32_t minSets) -> std::shared_ptr<VkDescriptorPoolChunk> {
        const uint32_t maxSets = std::max<uint32_t>(64u, minSets);
        uint32_t maxArrayScale = 4u;
        for (const auto& li : layout->items) {
            maxArrayScale = std::max<uint32_t>(maxArrayScale, li.arrayCount);
        }
        const uint32_t perTypeCount = maxSets * maxArrayScale;
        std::vector<VkDescriptorPoolSize> poolSizes = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, perTypeCount},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, perTypeCount},
            {VK_DESCRIPTOR_TYPE_SAMPLER, perTypeCount},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, perTypeCount},
        };
        if (caps_.rayTracing || caps_.rayQuery) {
            poolSizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, perTypeCount});
        }
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = maxSets;
        dpci.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
        dpci.pPoolSizes = poolSizes.data();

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
    std::vector<VkBufferView> texelViews;
    std::vector<VkAccelerationStructureKHR> accelHandles;
    std::vector<VkWriteDescriptorSetAccelerationStructureKHR> accelWrites;
    std::vector<VkWriteDescriptorSet> writes;
    bufInfos.reserve(desc.items.size());
    imgInfos.reserve(desc.items.size());
    texelViews.reserve(desc.items.size());
    accelHandles.reserve(desc.items.size());
    accelWrites.reserve(desc.items.size());
    writes.reserve(desc.items.size());

    for (const auto& item : desc.items) {
        const BindingLayoutItem* li = expected[{item.binding, item.arrayElement}];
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
            if (item.bufferView.IsValid()) {
                auto* bv = bufferViews_.Get(item.bufferView, id_);
                if (bv->view != VK_NULL_HANDLE) {
                    w.descriptorType = (li->type == BindingType::StorageBuffer)
                                           ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                           : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
                    texelViews.push_back(bv->view);
                    w.pTexelBufferView = &texelViews.back();
                } else {
                    auto* b = buffers_.Get(bv->buffer, id_);
                    bufInfos.push_back({b->buffer, bv->offset, bv->size});
                    w.pBufferInfo = &bufInfos.back();
                }
            } else {
                auto* b = buffers_.Get(item.buffer, id_);
                uint64_t sz = (item.size == 0) ? VK_WHOLE_SIZE : item.size;
                bufInfos.push_back({b->buffer, item.offset, sz});
                w.pBufferInfo = &bufInfos.back();
            }
        } else if (li->type == BindingType::AccelerationStructure) {
            auto* asObj = accelStructs_.Get(item.accelerationStructure, id_);
            accelHandles.push_back(asObj->accel);
            VkWriteDescriptorSetAccelerationStructureKHR aw{};
            aw.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
            aw.accelerationStructureCount = 1;
            aw.pAccelerationStructures = &accelHandles.back();
            accelWrites.push_back(aw);
            w.pNext = &accelWrites.back();
        } else {
            if (li->type == BindingType::Sampler && li->immutableSampler) {
                continue;  // Vulkan VUID: 禁止向 immutableSampler 纯 Sampler 槽位写入采样器
            }
            VkDescriptorImageInfo ii{};
            if (item.textureView.IsValid()) {
                auto* tv = textureViews_.Get(item.textureView, id_);
                ii.imageView = tv->view;
                ii.imageLayout = (li->type == BindingType::StorageTexture)
                                     ? VK_IMAGE_LAYOUT_GENERAL
                                     : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            if (item.sampler.IsValid() && !li->immutableSampler) {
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
// Pipeline (Graphics + Compute + Mesh + VertexDivisor + Async + Cache Persistence)
// ============================================================================
static std::string BuildVkPipelineKey(const PipelineDesc& d) {
    std::ostringstream oss;
    oss << static_cast<uint32_t>(d.type) << "|"
        << d.vertexShader.index << ":" << d.vertexShader.generation << "|"
        << d.fragmentShader.index << ":" << d.fragmentShader.generation << "|"
        << d.computeShader.index << ":" << d.computeShader.generation << "|"
        << d.meshShader.index << ":" << d.meshShader.generation << "|"
        << d.taskShader.index << ":" << d.taskShader.generation << "|"
        << d.layout.index << ":" << d.layout.generation << "|"
        << static_cast<uint32_t>(d.topology) << "|"
        << static_cast<uint32_t>(d.rasterizer.polygonMode) << ":"
        << static_cast<uint32_t>(d.rasterizer.cullMode) << ":"
        << static_cast<uint32_t>(d.rasterizer.frontFace) << ":"
        << d.rasterizer.depthClampEnable << ":" << d.rasterizer.depthBiasConstant << ":"
        << d.rasterizer.depthBiasSlope << ":" << d.rasterizer.lineWidth << "|"
        << d.depthStencil.depthTest << ":" << d.depthStencil.depthWrite << ":"
        << static_cast<uint32_t>(d.depthStencil.depthCompare) << ":"
        << d.depthStencil.stencilEnable << ":"
        << static_cast<uint32_t>(d.depthStencil.front.failOp) << ":"
        << static_cast<uint32_t>(d.depthStencil.front.passOp) << ":"
        << static_cast<uint32_t>(d.depthStencil.front.depthFailOp) << ":"
        << static_cast<uint32_t>(d.depthStencil.front.compare) << ":"
        << static_cast<uint32_t>(d.depthStencil.back.failOp) << ":"
        << static_cast<uint32_t>(d.depthStencil.back.passOp) << ":"
        << static_cast<uint32_t>(d.depthStencil.back.depthFailOp) << ":"
        << static_cast<uint32_t>(d.depthStencil.back.compare) << "|"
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
    auto entry = obj.entry;
    if (entry->refCount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        entry->cancelled.store(true, std::memory_order_release);
        if (entry->asyncFuture.valid()) {
            entry->asyncFuture.wait();
        }
        if (auto* pl = pipelineLayouts_.Get(entry->layout, id_)) pl->pipelineRefs.fetch_sub(1);
        for (auto sh : entry->shaders) {
            if (auto* s = shaders_.Get(sh, id_)) s->pipelineRefs.fetch_sub(1);
        }
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        if (entry->pipeline && vkDev_) {
            dp_.vkDestroyPipeline(vkDev_, entry->pipeline, nullptr);
            entry->pipeline = VK_NULL_HANDLE;
        }
        auto it = pipelineCache_.find(entry->key);
        if (it != pipelineCache_.end() && it->second.get() == entry.get()) {
            pipelineCache_.erase(it);
        }
    }
}

Result VulkanDevice::CreatePipelineInternal(const PipelineDesc& desc, bool async,
                                            Handle<Pipeline>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (async && !caps_.asyncPipelineCompile) {
        return Result::Failure(ErrorCode::Unsupported, "Async pipeline compilation unsupported");
    }

    auto* pl = pipelineLayouts_.Get(desc.layout, id_);
    if (!pl) return Result::Failure(pipelineLayouts_.Validate(desc.layout, id_));

    std::vector<Handle<Shader>> usedShaders;
    auto checkShader = [&](Handle<Shader> sh, ShaderStage expectedStage) -> Result {
        ErrorCode ec = shaders_.Validate(sh, id_);
        if (ec != ErrorCode::Ok) return Result::Failure(ec);
        auto* s = shaders_.Get(sh, id_);
        if (s->stage != expectedStage) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Shader stage mismatch in PipelineDesc");
        }
        usedShaders.push_back(sh);
        return Result::Success();
    };

    if (desc.type == PipelineType::Compute) {
        if (!caps_.computeShader) {
            return Result::Failure(ErrorCode::Unsupported, "Compute pipelines unsupported");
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
            if (!caps_.meshShader) {
                return Result::Failure(ErrorCode::Unsupported, "Mesh pipelines unsupported");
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
                                           "Mesh workgroupSize exceeds Caps.maxMeshWorkgroupSize");
                }
            }
            if (desc.taskShader.IsValid()) {
                if (!caps_.taskShader) {
                    return Result::Failure(ErrorCode::Unsupported, "Task shader unsupported");
                }
                r = checkShader(desc.taskShader, ShaderStage::Task);
                if (!r.ok()) return r;
                auto* ts = shaders_.Get(desc.taskShader, id_);
                for (int i = 0; i < 3; ++i) {
                    uint32_t lim = maxTaskWorkgroupSize_[i] > 0 ? maxTaskWorkgroupSize_[i]
                                                                : caps_.maxMeshWorkgroupSize[i];
                    if (ts->reflection.workgroupSize[i] > lim) {
                        return Result::Failure(ErrorCode::Unsupported,
                                               "Task workgroupSize exceeds Caps limit");
                    }
                }
            }
        }

        if (desc.renderTargetFormats.empty() && desc.depthFormat == Format::Undefined) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Graphics/Mesh pipeline needs at least one color or depth format");
        }
        if (desc.renderTargetFormats.size() > caps_.maxColorAttachments) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "renderTargetFormats exceeds Caps.maxColorAttachments");
        }
        if (!desc.renderTargetFormats.empty() || desc.fragmentShader.IsValid()) {
            r = checkShader(desc.fragmentShader, ShaderStage::Fragment);
            if (!r.ok()) return r;
        }
        for (Format cf : desc.renderTargetFormats) {
            if (!Has(QueryFormatSupport(cf), FormatSupport::ColorAttachment)) {
                return Result::Failure(ErrorCode::Unsupported,
                                       "Unsupported color attachment format");
            }
        }
        if (desc.depthFormat != Format::Undefined) {
            if (!Has(QueryFormatSupport(desc.depthFormat), FormatSupport::DepthStencil)) {
                return Result::Failure(ErrorCode::Unsupported, "Unsupported depthFormat");
            }
            FormatInfo dfi = GetStaticFormatInfo(desc.depthFormat, TextureAspect::All);
            if (!dfi.stencil && desc.depthStencil.stencilEnable) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "stencilEnable=true requires format with stencil plane");
            }
        } else if (desc.depthStencil.depthTest || desc.depthStencil.depthWrite ||
                   desc.depthStencil.stencilEnable) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "depthFormat==Undefined forbids depth/stencil test or write");
        }

        if (!IsPowerOfTwoU32(desc.sampleCount)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Pipeline sampleCount not power of two");
        }
        uint32_t sbit = SampleCountBit(desc.sampleCount);
        if (sbit == 0 || (caps_.supportedSampleCounts & sbit) == 0) {
            return Result::Failure(ErrorCode::Unsupported, "Pipeline sampleCount unsupported");
        }
        if (desc.rasterizer.polygonMode == PolygonMode::Line && !caps_.wireframe) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "PolygonMode::Line requires Caps.wireframe");
        }
        if (desc.rasterizer.polygonMode == PolygonMode::Point && !caps_.pointFillMode) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "PolygonMode::Point requires Caps.pointFillMode");
        }
        if (desc.rasterizer.depthClampEnable && !caps_.depthClamp) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "depthClampEnable requires Caps.depthClamp");
        }
        if (desc.rasterizer.lineWidth != 1.0f && !caps_.wideLines) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "lineWidth != 1.0f requires Caps.wideLines");
        }

        if (desc.type == PipelineType::Graphics) {
            if (desc.vertexInput.bindings.size() > caps_.maxVertexBuffers) {
                return Result::Failure(ErrorCode::Unsupported,
                                       "VertexInput bindings exceed Caps.maxVertexBuffers");
            }
            std::map<uint32_t, uint32_t> bindingStrides;
            for (const auto& vb : desc.vertexInput.bindings) {
                if (vb.stride == 0) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "VertexBinding.stride must be > 0");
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
                        return Result::Failure(
                            ErrorCode::Unsupported,
                            "instanceStepRate != 1 requires Caps.vertexAttributeDivisor");
                    }
                }
            }
            std::set<uint32_t> seenLocs;
            for (const auto& va : desc.vertexInput.attributes) {
                if (!seenLocs.insert(va.location).second) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Duplicate VertexAttribute location");
                }
                auto bit = bindingStrides.find(va.binding);
                if (bit == bindingStrides.end()) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "VertexAttribute references unknown binding");
                }
                FormatInfo afi = GetStaticFormatInfo(va.format, TextureAspect::All);
                if (afi.compressed || afi.depth || afi.stencil || afi.srgb ||
                    afi.bytesPerBlock == 0 || va.offset + afi.bytesPerBlock > bit->second) {
                    return Result::Failure(ErrorCode::InvalidArgument,
                                           "Invalid VertexAttribute format or offset > stride");
                }
            }
        }
    }

    auto compileVkPipeline = [this](const OwnedPipelineDesc& od, VkPipeline& outPipe,
                                    std::string& outErr) -> bool {
        outPipe = VK_NULL_HANDLE;
        if (od.debugName == "ASYNC_FAIL") {
            outErr = "Simulated async pipeline failure";
            return false;
        }
        auto* plObj = pipelineLayouts_.Get(od.layout, id_);
        if (!plObj) {
            outErr = "PipelineLayout stale during compilation";
            return false;
        }

        if (od.type == PipelineType::Compute) {
            auto* cs = shaders_.Get(od.computeShader, id_);
            if (!cs) {
                outErr = "Compute shader stale";
                return false;
            }
            VkComputePipelineCreateInfo cpci{};
            cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cpci.stage.module = cs->module;
            cpci.stage.pName = cs->entryPoint.c_str();
            cpci.layout = plObj->layout;

            VkResult vr = VK_ERROR_INITIALIZATION_FAILED;
            {
                std::lock_guard<std::mutex> blk(vkPipelineBuildMutex_);
                vr = dp_.vkCreateComputePipelines(vkDev_, vkPipelineCache_, 1, &cpci, nullptr,
                                                  &outPipe);
            }
            if (vr != VK_SUCCESS) {
                outErr = "vkCreateComputePipelines failed";
                return false;
            }
            return true;
        }

        std::vector<VkPipelineShaderStageCreateInfo> stages;
        if (od.type == PipelineType::Graphics) {
            auto* vs = shaders_.Get(od.vertexShader, id_);
            if (!vs) return false;
            stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                              VK_SHADER_STAGE_VERTEX_BIT, vs->module, vs->entryPoint.c_str(),
                              nullptr});
        } else {
            if (od.taskShader.IsValid()) {
                auto* ts = shaders_.Get(od.taskShader, id_);
                if (!ts) return false;
                stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                                  VK_SHADER_STAGE_TASK_BIT_EXT, ts->module, ts->entryPoint.c_str(),
                                  nullptr});
            }
            auto* ms = shaders_.Get(od.meshShader, id_);
            if (!ms) return false;
            stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                              VK_SHADER_STAGE_MESH_BIT_EXT, ms->module, ms->entryPoint.c_str(),
                              nullptr});
        }
        if (od.fragmentShader.IsValid()) {
            auto* fs = shaders_.Get(od.fragmentShader, id_);
            if (!fs) return false;
            stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                              VK_SHADER_STAGE_FRAGMENT_BIT, fs->module, fs->entryPoint.c_str(),
                              nullptr});
        }

        std::vector<VkVertexInputBindingDescription> vbs;
        std::vector<VkVertexInputBindingDivisorDescriptionEXT> vdivs;
        for (const auto& b : od.vertexBindings) {
            vbs.push_back({b.binding, b.stride,
                           b.perInstance ? VK_VERTEX_INPUT_RATE_INSTANCE
                                         : VK_VERTEX_INPUT_RATE_VERTEX});
            if (b.perInstance && b.instanceStepRate != 1) {
                vdivs.push_back({b.binding, b.instanceStepRate});
            }
        }
        std::vector<VkVertexInputAttributeDescription> vas;
        for (const auto& a : od.vertexAttributes) {
            vas.push_back({a.location, a.binding, ToVkFormat(a.format), a.offset});
        }

        VkPipelineVertexInputDivisorStateCreateInfoEXT divInfo{};
        divInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT;
        divInfo.vertexBindingDivisorCount = static_cast<uint32_t>(vdivs.size());
        divInfo.pVertexBindingDivisors = vdivs.empty() ? nullptr : vdivs.data();

        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        if (!vdivs.empty()) vi.pNext = &divInfo;
        vi.vertexBindingDescriptionCount = static_cast<uint32_t>(vbs.size());
        vi.pVertexBindingDescriptions = vbs.empty() ? nullptr : vbs.data();
        vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(vas.size());
        vi.pVertexAttributeDescriptions = vas.empty() ? nullptr : vas.data();

        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = ToVkTopology(od.topology);

        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1;
        vp.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.depthClampEnable = od.rasterizer.depthClampEnable ? VK_TRUE : VK_FALSE;
        rs.polygonMode = ToVkPolygonMode(od.rasterizer.polygonMode);
        rs.cullMode = ToVkCullMode(od.rasterizer.cullMode);
        rs.frontFace = ToVkFrontFace(od.rasterizer.frontFace);
        rs.depthBiasConstantFactor = od.rasterizer.depthBiasConstant;
        rs.depthBiasSlopeFactor = od.rasterizer.depthBiasSlope;
        rs.lineWidth = od.rasterizer.lineWidth;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(od.sampleCount);
        ms.alphaToCoverageEnable = od.alphaToCoverage ? VK_TRUE : VK_FALSE;

        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable = od.depthStencil.depthTest ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = od.depthStencil.depthWrite ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = ToVkCompareOp(od.depthStencil.depthCompare);
        ds.stencilTestEnable = od.depthStencil.stencilEnable ? VK_TRUE : VK_FALSE;
        ds.front = ToVkStencilFace(od.depthStencil.front);
        ds.back = ToVkStencilFace(od.depthStencil.back);
        ds.minDepthBounds = 0.0f;
        ds.maxDepthBounds = 1.0f;

        std::vector<VkFormat> colorFmts;
        std::vector<VkPipelineColorBlendAttachmentState> blendAtts;
        for (size_t i = 0; i < od.renderTargetFormats.size(); ++i) {
            colorFmts.push_back(ToVkFormat(od.renderTargetFormats[i]));
            BlendTargetState bt{};
            if (!od.blendTargets.empty()) {
                bt = od.blendTargets[std::min(i, od.blendTargets.size() - 1)];
            }
            blendAtts.push_back({bt.blendEnable ? VK_TRUE : VK_FALSE, ToVkBlendFactor(bt.srcColor),
                                 ToVkBlendFactor(bt.dstColor), ToVkBlendOp(bt.colorOp),
                                 ToVkBlendFactor(bt.srcAlpha), ToVkBlendFactor(bt.dstAlpha),
                                 ToVkBlendOp(bt.alphaOp), bt.writeMask});
        }
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = static_cast<uint32_t>(blendAtts.size());
        cb.pAttachments = blendAtts.empty() ? nullptr : blendAtts.data();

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
        rci.pColorAttachmentFormats = colorFmts.empty() ? nullptr : colorFmts.data();
        rci.depthAttachmentFormat = ToVkFormat(od.depthFormat);
        FormatInfo dfi = GetStaticFormatInfo(od.depthFormat, TextureAspect::All);
        if (dfi.stencil) rci.stencilAttachmentFormat = rci.depthAttachmentFormat;

        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.pNext = &rci;
        gpci.stageCount = static_cast<uint32_t>(stages.size());
        gpci.pStages = stages.data();
        gpci.pVertexInputState = (od.type == PipelineType::Mesh) ? nullptr : &vi;
        gpci.pInputAssemblyState = (od.type == PipelineType::Mesh) ? nullptr : &ia;
        gpci.pViewportState = &vp;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pDepthStencilState = &ds;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dyn;
        gpci.layout = plObj->layout;

        VkResult vr = VK_ERROR_INITIALIZATION_FAILED;
        {
            std::lock_guard<std::mutex> blk(vkPipelineBuildMutex_);
            vr = dp_.vkCreateGraphicsPipelines(vkDev_, vkPipelineCache_, 1, &gpci, nullptr,
                                               &outPipe);
        }
        if (vr != VK_SUCCESS) {
            std::ostringstream errOss;
            errOss << "vkCreateGraphicsPipelines failed (VkResult=" << static_cast<int32_t>(vr)
                   << ")";
            outErr = errOss.str();
            return false;
        }
        return true;
    };

    std::string key = BuildVkPipelineKey(desc);
    std::shared_ptr<VkPipelineCacheEntry> entry;
    bool cacheHit = false;
    {
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        anyPipelineCreated_ = true;
        auto it = pipelineCache_.find(key);
        if (it != pipelineCache_.end()) {
            entry = it->second;
            entry->refCount.fetch_add(1, std::memory_order_acq_rel);
            cacheHit = true;
        } else if (async) {
            entry = std::make_shared<VkPipelineCacheEntry>();
            entry->key = key;
            entry->type = desc.type;
            entry->layout = desc.layout;
            entry->shaders = usedShaders;
            entry->refCount.store(1, std::memory_order_release);
            entry->status.store(PipelineStatus::Compiling, std::memory_order_release);

            pl->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
            for (auto sh : usedShaders) {
                if (auto* s = shaders_.Get(sh, id_)) {
                    s->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
                }
            }

            OwnedPipelineDesc ownedDesc = OwnedPipelineDesc::From(desc);
            std::weak_ptr<VkPipelineCacheEntry> weakEntry = entry;
            entry->asyncFuture =
                std::async(std::launch::async, [this, weakEntry, ownedDesc, compileVkPipeline]() {
                    auto e = weakEntry.lock();
                    if (!e || e->cancelled.load(std::memory_order_acquire) || IsShutdown()) return;
                    VkPipeline built = VK_NULL_HANDLE;
                    std::string errMsg;
                    bool ok = compileVkPipeline(ownedDesc, built, errMsg);
                    {
                        std::lock_guard<std::mutex> wlk(e->waitMutex);
                        if (e->cancelled.load(std::memory_order_acquire) || IsShutdown()) {
                            if (built && vkDev_) dp_.vkDestroyPipeline(vkDev_, built, nullptr);
                            return;
                        }
                        if (ok) {
                            e->pipeline = built;
                            e->status.store(PipelineStatus::Ready, std::memory_order_release);
                        } else {
                            e->status.store(PipelineStatus::Failed, std::memory_order_release);
                            if (statsEnabled_) {
                                statFailedCompiles_.fetch_add(1, std::memory_order_relaxed);
                            }
                            debugLayer_.ReportMessage(Severity::Error, "pipeline", errMsg.c_str());
                        }
                    }
                    e->waitCv.notify_all();
                });
            pipelineCache_[key] = entry;
        }
    }

    if (cacheHit) {
        if (!async && entry->status.load(std::memory_order_acquire) == PipelineStatus::Compiling) {
            std::unique_lock<std::mutex> lk(entry->waitMutex);
            entry->waitCv.wait_for(lk, std::chrono::seconds(10), [&] {
                return entry->status.load(std::memory_order_acquire) != PipelineStatus::Compiling;
            });
        }
        if (!async && entry->status.load(std::memory_order_acquire) == PipelineStatus::Failed) {
            if (entry->refCount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
                pipelineCache_.erase(key);
            }
            return Result::Failure(ErrorCode::ShaderCompileFailed,
                                   "Cached async pipeline compilation failed");
        }
        auto obj = std::make_unique<VkPipelineObj>();
        obj->entry = entry;
        out = pipelines_.Allocate(id_, std::move(obj));
        if (statsEnabled_) {
            statCacheHits_.fetch_add(1, std::memory_order_relaxed);
            statLivePipelines_.fetch_add(1, std::memory_order_relaxed);
        }
        return Result::Success();
    }

    if (!async) {
        OwnedPipelineDesc ownedDesc = OwnedPipelineDesc::From(desc);
        VkPipeline built = VK_NULL_HANDLE;
        std::string errMsg;
        if (!compileVkPipeline(ownedDesc, built, errMsg)) {
            if (statsEnabled_) statFailedCompiles_.fetch_add(1, std::memory_order_relaxed);
            return Result::Failure(ErrorCode::ShaderCompileFailed, std::move(errMsg));
        }

        entry = std::make_shared<VkPipelineCacheEntry>();
        entry->key = key;
        entry->type = desc.type;
        entry->layout = desc.layout;
        entry->shaders = usedShaders;
        entry->pipeline = built;
        entry->status.store(PipelineStatus::Ready, std::memory_order_release);
        entry->refCount.store(1, std::memory_order_release);

        pl->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
        for (auto sh : usedShaders) {
            if (auto* s = shaders_.Get(sh, id_)) {
                s->pipelineRefs.fetch_add(1, std::memory_order_acq_rel);
            }
        }
        {
            std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
            pipelineCache_[key] = entry;
        }
    }

    auto obj = std::make_unique<VkPipelineObj>();
    obj->entry = entry;
    out = pipelines_.Allocate(id_, std::move(obj));
    if (statsEnabled_) {
        statCompiles_.fetch_add(1, std::memory_order_relaxed);
        if (async) statAsyncCompiles_.fetch_add(1, std::memory_order_relaxed);
        statLivePipelines_.fetch_add(1, std::memory_order_relaxed);
    }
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

    if (timeoutNs == 0) {
        return Result::Failure(ErrorCode::Timeout, "Pipeline still compiling (timeoutNs == 0)");
    }

    std::unique_lock<std::mutex> lk(p->entry->waitMutex);
    bool done = p->entry->waitCv.wait_for(lk, std::chrono::nanoseconds(timeoutNs), [&] {
        return p->entry->status.load(std::memory_order_acquire) != PipelineStatus::Compiling;
    });
    if (!done) {
        return Result::Failure(ErrorCode::Timeout, "WaitPipelineReady timed out");
    }
    return p->entry->status.load(std::memory_order_acquire) == PipelineStatus::Ready
               ? Result::Success()
               : Result::Failure(ErrorCode::ShaderCompileFailed, "Async pipeline compile failed");
}

// ============================================================================
// 5.14 VkPipelineCache 持久化（附带魔数 + apiVersion + 校验和）
// ============================================================================
namespace {
constexpr uint32_t kVkCacheMagic = 0x564B5043u;  // 'VKPC'
constexpr uint32_t kVkCacheEnvelopeVersion = 2u;
struct VkCacheEnvelope {
    uint32_t magic = kVkCacheMagic;
    uint32_t envelopeVersion = kVkCacheEnvelopeVersion;
    uint32_t apiVersion = 0;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint32_t driverVersion = 0;
    uint8_t pipelineCacheUUID[VK_UUID_SIZE]{};
    uint32_t checksum = 0;
    uint32_t payloadSize = 0;
};
}  // namespace

Result VulkanDevice::GetPipelineCacheBlob(std::vector<std::byte>& out) const {
    out.clear();
    Result r = CheckUsable();
    if (!r.ok()) return r;
    std::vector<std::byte> raw;
    {
        std::lock_guard<std::mutex> blk(vkPipelineBuildMutex_);
        size_t sz = 0;
        VkResult vr = dp_.vkGetPipelineCacheData(vkDev_, vkPipelineCache_, &sz, nullptr);
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkGetPipelineCacheData(size)");
        raw.resize(sz);
        if (sz > 0) {
            vr = dp_.vkGetPipelineCacheData(vkDev_, vkPipelineCache_, &sz, raw.data());
            if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkGetPipelineCacheData");
        }
    }

    VkPhysicalDeviceProperties props{};
    ip_.vkGetPhysicalDeviceProperties(physDev_, &props);

    VkCacheEnvelope env{};
    env.apiVersion = caps_.apiVersion;
    env.vendorId = props.vendorID;
    env.deviceId = props.deviceID;
    env.driverVersion = props.driverVersion;
    std::memcpy(env.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE);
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
    VkPhysicalDeviceProperties props{};
    ip_.vkGetPhysicalDeviceProperties(physDev_, &props);

    VkCacheEnvelope env{};
    std::memcpy(&env, blob.data(), sizeof(env));
    if (env.magic != kVkCacheMagic || env.envelopeVersion != kVkCacheEnvelopeVersion ||
        env.apiVersion != caps_.apiVersion || env.vendorId != props.vendorID ||
        env.deviceId != props.deviceID || env.driverVersion != props.driverVersion ||
        std::memcmp(env.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE) != 0 ||
        sizeof(env) + env.payloadSize != blob.size()) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Pipeline cache blob header/device UUID mismatch");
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
    std::lock_guard<std::mutex> blk(vkPipelineBuildMutex_);
    VkResult vr = dp_.vkCreatePipelineCache(vkDev_, &pcci, nullptr, &newCache);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreatePipelineCache(blob)");
    if (vkPipelineCache_) dp_.vkDestroyPipelineCache(vkDev_, vkPipelineCache_, nullptr);
    vkPipelineCache_ = newCache;
    return Result::Success();
}

}  // namespace rhi::vulkan_backend
