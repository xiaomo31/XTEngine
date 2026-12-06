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

layout(location = 0) out vec2 outUv;
layout(location = 1) flat out uint outInstancePlus1;
layout(location = 2) flat out uint outLodAndMat;

void main() {
    InstanceData inst = bInst.instances[gl_InstanceIndex];
    vec3 worldPos = inPos * inst.centerAndRadius.w + inst.centerAndRadius.xyz;
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
    outUv = inUv;
    outInstancePlus1 = uint(gl_InstanceIndex) + 1u;

    uint matCount = max(1u, uCam.bindlessSlots.w);
    uint matId = (inst.color.a >= 1.5)
                     ? (uint(inst.color.a - 2.0 + 0.5) % matCount)
                     : (inst.firstInstance % matCount);
    uint lodLevel = (abs(inTangent.w) > 2.5) ? 2u : ((abs(inTangent.w) > 1.5) ? 1u : 0u);
    outLodAndMat = (matId & 0xFFFFu) | ((lodLevel & 3u) << 30u);
}
