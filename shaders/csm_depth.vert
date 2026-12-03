#version 450

layout(set = 0, binding = 0) uniform CsmUBO {
    mat4 lightViewProj[3];
    vec4 splitDepths;       // x=split0, y=split1, z=split2, w=maxShadowDist
    vec4 shadowParams;      // x=invMapSize, y=depthBias, z=normalBias, w=pcfRadiusTexels
} uCsm;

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

layout(push_constant) uniform CsmDrawPC {
    uint cascadeIndex;
    uint pad0;
    uint pad1;
    uint pad2;
} pc;

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;

void main() {
    InstanceData inst = bInst.instances[gl_InstanceIndex];
    vec3 worldPos = inPos * inst.centerAndRadius.w + inst.centerAndRadius.xyz;
    uint cIdx = min(pc.cascadeIndex, 2u);
    gl_Position = uCsm.lightViewProj[cIdx] * vec4(worldPos, 1.0);
}
