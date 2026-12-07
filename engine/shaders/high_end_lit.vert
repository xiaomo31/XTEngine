#version 450

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 viewProj;
    vec4 cameraPosAndTime;
    vec4 lightDirAndAmbient;
    mat4 invViewProj;
    vec4 invViewportAndFlags;
    uvec4 bindlessSlots;
} uCam;

struct InstanceData {
    vec4 centerAndRadius;
    vec4 color;
    uint indexCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
};

layout(std430, set = 0, binding = 1) readonly buffer InstanceBuf {
    InstanceData instances[];
} bInst;

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUv;
layout(location = 3) out vec4 outColor;
layout(location = 4) flat out uint outMaterialId;
layout(location = 5) out vec4 outTangent;

void main() {
    InstanceData inst = bInst.instances[gl_InstanceIndex];
    vec3 worldPos = inPos * inst.centerAndRadius.w + inst.centerAndRadius.xyz;
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
    outWorldPos = worldPos;
    outNormal = normalize(inNormal);
    outUv = inUv;
    outColor = vec4(inst.color.rgb, 1.0);
    uint matCount = max(1u, uCam.bindlessSlots.w);
    uint matId = (inst.color.a >= 1.5)
                     ? (uint(inst.color.a - 2.0 + 0.5) % matCount)
                     : (inst.firstInstance % matCount);
    uint lodLevel = (abs(inTangent.w) > 2.5) ? 2u : ((abs(inTangent.w) > 1.5) ? 1u : 0u);
    uint clusterId = (uint(gl_InstanceIndex) + 1u) & 0x3FFFu;
    outMaterialId = (matId & 0xFFFFu) | (clusterId << 16u) | ((lodLevel & 3u) << 30u);
    float tLen = length(inTangent.xyz);
    outTangent = vec4((tLen > 1e-5) ? (inTangent.xyz / tLen) : vec3(1.0, 0.0, 0.0),
                      (inTangent.w < 0.0) ? -1.0 : 1.0);
}
