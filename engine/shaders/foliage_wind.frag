#version 450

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

layout(set = 0, binding = 1) uniform TerrainUBO {
    vec4 originSizeRes;
    vec4 heightWaterWind;
    vec4 foliageTimeDebug;  // x = foliageDensity, y = timeSec, z = debugMode, w = sunDayFactor
    vec4 sunColorWindAngle; // rgb = sunColor, w = windAngleRad
    vec4 frustumPlanes[6];
} uTerr;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inBladeUv;
layout(location = 3) in float inHash;

layout(location = 0) out vec4 outHdrColor;

void main() {
    float tH = clamp(inBladeUv.y, 0.0, 1.0);

    if (uTerr.foliageTimeDebug.z > 0.5) {
        outHdrColor = vec4(mix(vec3(0.05, 0.45, 0.14), vec3(0.55, 1.0, 0.25), tH), 1.0);
        return;
    }

    vec3 N = normalize(inNormal);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);
    vec3 toCam = uCam.cameraPosAndTime.xyz - inWorldPos;
    float dist = length(toCam);
    vec3 V = toCam / max(dist, 1e-5);
    float dayF = clamp(uTerr.foliageTimeDebug.w, 0.06, 1.0);

    // Rich botanical color gradient: shadowed earthy root -> sunlit emerald -> golden tips
    vec3 rootCol = vec3(0.06, 0.15, 0.04);
    vec3 midCol = mix(vec3(0.14, 0.34, 0.09), vec3(0.22, 0.42, 0.11), inHash);
    vec3 tipCol = mix(vec3(0.32, 0.52, 0.14), vec3(0.46, 0.56, 0.18), inHash);
    vec3 albedo = mix(rootCol, mix(midCol, tipCol, tH), smoothstep(0.0, 0.85, tH));

    // Wrapped two-sided diffuse + sunset backlit translucent SSS glow through grass blades
    float wrapDiff = clamp((dot(N, L) + 0.45) / 1.45, 0.0, 1.0);
    float blBase = clamp(dot(-V, L), 0.0, 1.0);
    float backLit = (blBase * blBase * blBase) * (0.35 + 0.65 * tH);
    vec3 sunCol = uTerr.sunColorWindAngle.rgb * (2.6 * dayF);
    vec3 direct = albedo * sunCol * (wrapDiff + backLit * 0.85);

    // Root-to-tip vertical ambient occlusion
    float ao = 0.32 + 0.68 * tH;
    float sunsetBand = clamp(1.0 - abs(L.y - 0.14) * 3.8, 0.0, 1.0);
    vec3 skyAmb = mix(vec3(0.07, 0.13, 0.24), vec3(0.36, 0.48, 0.62), dayF);
    skyAmb = mix(skyAmb, vec3(0.62, 0.36, 0.22), sunsetBand * 0.55);
    vec3 color = direct + albedo * skyAmb * ao;

    // Distance aerial perspective haze
    if (dist > 22.0) {
        float fogF = 1.0 - exp(-(dist - 22.0) * 0.0065);
        vec3 horizonHaze = mix(vec3(0.06, 0.09, 0.16), vec3(0.52, 0.58, 0.68), dayF);
        horizonHaze = mix(horizonHaze, vec3(0.86, 0.48, 0.26), sunsetBand * 0.65);
        color = mix(color, horizonHaze, clamp(fogF, 0.0, 0.65));
    }

    outHdrColor = vec4(color, 1.0);
}
