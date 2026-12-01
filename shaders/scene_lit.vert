#version 450

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 viewProj;
    vec4 cameraPosAndTime;
    vec4 lightDirAndAmbient;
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

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec4 outColor;
layout(location = 2) out vec2 outUv;
layout(location = 3) out vec3 outLightDir;
layout(location = 4) out float outAmbient;

void main() {
    InstanceData inst = bInst.instances[gl_InstanceIndex];
    vec3 worldPos = inPos * inst.centerAndRadius.w + inst.centerAndRadius.xyz;
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
    outNormal = inNormal;
    outColor = inst.color;
    outUv = inUv;
    outLightDir = uCam.lightDirAndAmbient.xyz;
    outAmbient = uCam.lightDirAndAmbient.w;
}
