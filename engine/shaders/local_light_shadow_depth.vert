#version 450

layout(set = 0, binding = 0) uniform LocalShadowUBO {
    mat4 lightViewProj[4];
    vec4 atlasRects[4];      // xy = offset in [0..1], zw = scale (0.5, 0.5)
    uvec4 lightIndices;      // index into ClusterLightGpu[] for each slot (0xFFFFFFFF = inactive)
    vec4 shadowParams;       // x = activeCount, y = bias, z = pcfRadiusTexels, w = atlasSize
} uLocalShadow;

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

layout(push_constant) uniform LocalShadowDepthPC {
    uint slotIndex;
} pc;

layout(location = 0) in vec3 inPos;

void main() {
    InstanceData inst = bInst.instances[gl_InstanceIndex];
    vec3 worldPos = inPos * inst.centerAndRadius.w + inst.centerAndRadius.xyz;
    uint slot = min(pc.slotIndex, 3u);
    gl_Position = uLocalShadow.lightViewProj[slot] * vec4(worldPos, 1.0);
}
