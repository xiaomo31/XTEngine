#version 450

struct GpuParticle {
    vec4 posAge;
    vec4 velLife;
    vec4 colorStart;
    vec4 colorEnd;
    vec4 sizeFlags;
};

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 viewProj;
    vec4 cameraPosAndTime;
    vec4 lightDirAndAmbient;
    mat4 invViewProj;
    vec4 invViewportAndFlags;
    uvec4 bindlessSlots;
    mat4 prevViewProj;
    vec4 hizParams;
    vec4 jitterAndPrevJitter;
    uvec4 extraSlots;
    vec4 lightingParams;
    vec4 reserved[4];
} uCam;

layout(set = 0, binding = 1) uniform ParticleFrameUBO {
    vec4 simParams;
    vec4 cameraPosTime;
    vec4 cameraRight; // xyz = right, w = debugHeatmap
    vec4 cameraUp;    // xyz = up, w = maxParticles
    uvec4 counts;
} uFrame;

layout(std430, set = 0, binding = 2) readonly buffer ParticlePoolBuffer {
    GpuParticle particles[];
};

layout(std430, set = 0, binding = 3) readonly buffer AliveListBuffer {
    uint aliveIndices[];
};

layout(location = 0) out vec2 outQuadUv;
layout(location = 1) out vec4 outColor;
layout(location = 2) out vec3 outWorldPos;
layout(location = 3) out vec4 outParams; // x = softFade, y = isAdditive, z = isStreak, w = ageNorm

const vec2 kQuadOffsets[6] = vec2[6](
    vec2(-1.0, -1.0),
    vec2( 1.0, -1.0),
    vec2( 1.0,  1.0),
    vec2(-1.0, -1.0),
    vec2( 1.0,  1.0),
    vec2(-1.0,  1.0)
);

void main() {
    uint inst = uint(gl_InstanceIndex);
    uint corner = uint(gl_VertexIndex) % 6u;
    uint pIdx = aliveIndices[inst];
    GpuParticle p = particles[pIdx];

    float maxLife = max(p.velLife.w, 1e-4);
    float ageNorm = clamp(p.posAge.w / maxLife, 0.0, 1.0);
    float radius = mix(p.sizeFlags.x, p.sizeFlags.y, ageNorm);
    vec4 col = mix(p.colorStart, p.colorEnd, ageNorm);

    // Smooth fade-in over first 8% of lifetime to prevent harsh popping
    float fadeIn = clamp(ageNorm / 0.08, 0.0, 1.0);
    col.a *= fadeIn;

    uint flags = floatBitsToUint(p.sizeFlags.w);
    bool isAdditive = (flags & 1u) != 0u;
    bool velStretch = (flags & 2u) != 0u;
    float stretchScale = max(1.0, float((flags >> 24u) & 255u) / 255.0 * 16.0);

    vec2 q = kQuadOffsets[corner];
    vec3 center = p.posAge.xyz;
    vec3 rightAxis = uFrame.cameraRight.xyz;
    vec3 upAxis = uFrame.cameraUp.xyz;
    float width = radius;
    float height = radius;

    if (velStretch) {
        vec3 vel = p.velLife.xyz;
        float speed = length(vel);
        vec3 velDir = (speed > 0.05) ? (vel / speed) : vec3(0.0, -1.0, 0.0);
        vec3 viewDir = normalize(center - uCam.cameraPosAndTime.xyz);
        vec3 side = cross(viewDir, velDir);
        float sideLen = length(side);
        rightAxis = (sideLen > 1e-4) ? (side / sideLen) : uFrame.cameraRight.xyz;
        upAxis = velDir;
        width = radius;
        height = radius * stretchScale * clamp(0.45 + speed * 0.08, 0.65, 2.2);
    }

    vec3 worldPos = center + rightAxis * (q.x * width) + upAxis * (q.y * height);

    outQuadUv = q;
    outColor = col;
    outWorldPos = worldPos;
    outParams = vec4(p.sizeFlags.z, isAdditive ? 1.0 : 0.0, velStretch ? 1.0 : 0.0, ageNorm);
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
}
