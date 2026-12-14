#version 450

// M27 / E14: Screen-Space Depth-Projected OBB Decals Vertex Shader (up to 256 Instanced OBBs)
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

struct DecalGpu {
    mat4 model;
    mat4 invModel;
    vec4 tintAndAlpha;     // rgb = linear tint, w = base opacity * fadeAlpha
    vec4 typeFadeRough;    // x = type (0=Footprint,1=Puddle,2=Moss,3=Rune), y = roughnessOverride, z = ageSec, w = pad
};

layout(std430, set = 0, binding = 2) readonly buffer DecalBuf {
    DecalGpu decals[];
} bDecals;

layout(location = 0) in vec3 inPos;  // Unit cube [-0.5, 0.5]^3

layout(location = 0) flat out uint outDecalIndex;

void main() {
    uint idx = uint(gl_InstanceIndex);
    outDecalIndex = idx;
    vec4 worldPos = bDecals.decals[idx].model * vec4(inPos, 1.0);
    gl_Position = uCam.viewProj * worldPos;
}
