#version 450

layout(location = 0) in vec3 inCurrPos;
layout(location = 1) in vec3 inPrevPos;

struct InstanceData {
    vec4 centerAndRadius;
    vec4 color;
    uint indexCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
};

layout(set = 0, binding = 0) uniform VelocityUBO {
    mat4 currJitteredVP;
    mat4 currUnjitteredVP;
    mat4 prevUnjitteredVP;
    vec4 params;  // x = hasPrevVertices (1.0 if valid), yzw = reserved
} uVel;

layout(std430, set = 0, binding = 1) readonly buffer InstanceBuffer {
    InstanceData instances[];
} uInst;

layout(location = 0) out vec4 vCurrClip;
layout(location = 1) out vec4 vPrevClip;

void main() {
    InstanceData inst = uInst.instances[gl_InstanceIndex];
    vec3 currWorld = inCurrPos * inst.centerAndRadius.w + inst.centerAndRadius.xyz;
    vec3 prevLocal = (uVel.params.x > 0.5) ? inPrevPos : inCurrPos;
    vec3 prevWorld = prevLocal * inst.centerAndRadius.w + inst.centerAndRadius.xyz;

    gl_Position = uVel.currJitteredVP * vec4(currWorld, 1.0);
    vCurrClip = uVel.currUnjitteredVP * vec4(currWorld, 1.0);
    vPrevClip = uVel.prevUnjitteredVP * vec4(prevWorld, 1.0);
}
