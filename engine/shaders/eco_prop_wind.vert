#version 450

// M27 / E14: Island Ecology Props Vertex Shader (Dual-Frequency Wind-Swaying Trees & Rigid Rocks)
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

layout(set = 0, binding = 1) uniform EcoPropUBO {
    vec4 frustumPlanes[6];
    vec4 camPosAndCounts;
    vec4 lodAndWind;             // x = lod0MaxDist, y = cullMaxDist, z = windSpeed, w = timeSec
    vec4 windSunDebug;           // x = windAngleRad, y = dayFactor, z = debugMode, w = hizEnabled
    vec4 sunColorAndWater;       // rgb = sunColor, w = waterLevel
    uvec4 bucketIndexCounts[2];
    uvec4 bucketFirstIndices[2];
    ivec4 bucketVertexOffsets[2];
    mat4 viewProj;
    vec4 hizParams;
} uEco;

struct EcoPropGpu {
    vec4 posAndScale;            // xyz = worldPos, w = uniformScale
    vec4 yawKindPhaseRadius;     // x = yawRad, y = kind (0=Palm,1=Pine,2=Rock), z = phase, w = lod
};

layout(std430, set = 0, binding = 2) readonly buffer EcoPropVisibleBuf {
    EcoPropGpu props[];
} bVisible;

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inWindPart;  // x = windWeight [0..1], y = partId (0=bark,1=palmFrond,2=pineCanopy,3=rock,4=coconut)

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outWorldNormal;
layout(location = 2) out vec4 outPropInfo;  // x = partId, y = kind, z = lod, w = heightWindWeight

void main() {
    EcoPropGpu prop = bVisible.props[gl_InstanceIndex];
    float scale = prop.posAndScale.w;
    float yaw = prop.yawKindPhaseRadius.x;
    float kind = prop.yawKindPhaseRadius.y;
    float phase = prop.yawKindPhaseRadius.z;
    float lod = prop.yawKindPhaseRadius.w;

    float cy = cos(yaw);
    float sy = sin(yaw);
    vec3 localP = inPos * scale;
    vec3 rotP = vec3(localP.x * cy - localP.z * sy, localP.y, localP.x * sy + localP.z * cy);
    vec3 rotN = normalize(vec3(inNormal.x * cy - inNormal.z * sy, inNormal.y,
                               inNormal.x * sy + inNormal.z * cy));

    // Dual-frequency wind sway for palm/pine trunks & fluttering fronds/needles (rocks stay rigid)
    float windWeight = inWindPart.x;
    float partId = inWindPart.y;
    if (kind < 1.5 && windWeight > 0.005) {
        float windSpeed = clamp(uEco.lodAndWind.z, 1.0, 28.0);
        float timeSec = uEco.lodAndWind.w;
        float windAng = uEco.windSunDebug.x;
        vec2 windDir = vec2(cos(windAng), sin(windAng));
        vec2 windPerp = vec2(-windDir.y, windDir.x);

        float amp = (0.045 + windSpeed * 0.011) * scale;
        float mainSway = sin(timeSec * (1.25 + windSpeed * 0.075) + phase) * 0.72 +
                         sin(timeSec * 0.55 + phase * 1.7) * 0.28;
        float bend = windWeight * windWeight * amp * mainSway;
        rotP.xz += windDir * bend;
        rotP.y -= abs(bend) * 0.14;

        if (partId > 0.5 && partId < 2.5) {
            float flutter = sin(timeSec * (3.8 + windSpeed * 0.18) + phase * 2.3 +
                                inPos.x * 2.4 + inPos.z * 2.1);
            float fAmp = windWeight * (0.035 + windSpeed * 0.0045) * scale;
            rotP.xz += windPerp * (flutter * fAmp);
            rotP.y += flutter * fAmp * 0.55;
        }
    }

    vec3 worldPos = prop.posAndScale.xyz + rotP;
    outWorldPos = worldPos;
    outWorldNormal = rotN;
    outPropInfo = vec4(partId, kind, lod, windWeight);
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
}
