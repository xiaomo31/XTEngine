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

layout(set = 0, binding = 1) uniform texture2D tSkyEnv;
layout(set = 0, binding = 2) uniform sampler sSkyLinear;
layout(set = 0, binding = 3) uniform texture2D tTransmittance;
layout(set = 0, binding = 4) uniform texture2D tVolClouds;

layout(push_constant) uniform SkyboxPC {
    float exposure;
    float skyMode;       // 0 = analytical sky, 1 = equirect SkyEnv, 2 = Hillaire SkyView LUT
    float sunIntensity;
    float cloudBlend;    // > 0 composites tVolClouds onto skybox
} pc;

layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;
const float kGroundRadiusKm = 6360.0;
const float kAtmosphereRadiusKm = 6460.0;

vec2 DirToEquirectUv(vec3 d) {
    float phi = atan(d.z, d.x);
    float theta = acos(clamp(d.y, -1.0, 1.0));
    return vec2(phi / (2.0 * kPi) + 0.5, theta / kPi);
}

vec2 DirToSkyViewUv(vec3 d) {
    float azimuth = atan(d.z, d.x);
    float elevation = asin(clamp(d.y, -1.0, 1.0));
    float u = azimuth / (2.0 * kPi) + 0.5;
    float s = (elevation >= 0.0) ? 1.0 : -1.0;
    float adj = sqrt(clamp(abs(elevation) / (kPi * 0.5), 0.0, 1.0));
    float v = 0.5 + 0.5 * s * adj;
    return vec2(fract(u), clamp(v, 0.002, 0.998));
}

vec2 TransmittanceUv(float r, float cosTheta) {
    float H = sqrt(kAtmosphereRadiusKm * kAtmosphereRadiusKm - kGroundRadiusKm * kGroundRadiusKm);
    float rho = sqrt(max(r * r - kGroundRadiusKm * kGroundRadiusKm, 0.0));
    float disc = r * r * (cosTheta * cosTheta - 1.0) + kAtmosphereRadiusKm * kAtmosphereRadiusKm;
    float d = max(0.0, -r * cosTheta + sqrt(max(disc, 0.0)));
    float dMin = kAtmosphereRadiusKm - r;
    float dMax = rho + H;
    float u = clamp((d - dMin) / max(dMax - dMin, 1e-4), 0.0, 1.0);
    float v = clamp(rho / max(H, 1e-4), 0.0, 1.0);
    return vec2(u, v);
}

vec3 EvalAnalyticalSky(vec3 dir, vec3 sunDir, float sunPower) {
    vec3 zenithColor = vec3(0.18, 0.42, 0.85);
    vec3 horizonColor = vec3(0.72, 0.82, 0.94);
    vec3 groundColor = vec3(0.16, 0.14, 0.12);

    float upFactor = clamp(dir.y, 0.0, 1.0);
    float downFactor = clamp(-dir.y, 0.0, 1.0);
    vec3 sky = mix(horizonColor, zenithColor, pow(upFactor, 0.55));
    vec3 env = (dir.y >= 0.0) ? sky : mix(horizonColor * 0.55, groundColor, pow(downFactor, 0.45));

    float sunCos = max(dot(dir, sunDir), 0.0);
    vec3 sunHalo = vec3(1.0, 0.86, 0.65) * pow(sunCos, 24.0) * 0.85;
    vec3 sunDisc = vec3(1.0, 0.95, 0.85) * smoothstep(0.9965, 0.9992, sunCos) * (sunPower * 3.5);
    return env + sunHalo + sunDisc;
}

void main() {
    uint debugMode = uint(uCam.reserved[0].x + 0.5);
    // debugMode == 8u (SSR) needs real skybox; debugMode == 18u (CLOUDS) isolates clouds + atmosphere
    if (debugMode != 0u && debugMode != 8u && debugMode != 18u) {
        if (debugMode == 1u) {
            outHdrColor = vec4(0.0, 0.0, 0.0, 1.0);
        } else if (debugMode == 5u || debugMode == 6u) {
            outHdrColor = vec4(0.10, 0.12, 0.16, 1.0);
        } else {
            outHdrColor = vec4(0.05, 0.06, 0.08, 1.0);
        }
        return;
    }

    vec4 ndc = vec4(inUv.x * 2.0 - 1.0, 1.0 - inUv.y * 2.0, 1.0, 1.0);
    vec4 worldH = uCam.invViewProj * ndc;
    vec3 worldPos = worldH.xyz / max(abs(worldH.w), 1e-6) * (worldH.w < 0.0 ? -1.0 : 1.0);
    vec3 dir = normalize(worldPos - uCam.cameraPosAndTime.xyz);
    vec3 sunDir = normalize(uCam.lightDirAndAmbient.xyz);

    vec3 skyColor;
    if (pc.skyMode > 1.5) {
        // M22: Hillaire 2020 Multi-Scattering SkyView LUT + physical solar disc
        skyColor = texture(sampler2D(tSkyEnv, sSkyLinear), DirToSkyViewUv(dir)).rgb;
        if (dir.y > -0.02 && sunDir.y > -0.04) {
            float sunCos = dot(dir, sunDir);
            float discMask = smoothstep(0.99915, 0.99975, sunCos);
            if (discMask > 0.0) {
                vec3 sunTrans = texture(
                    sampler2D(tTransmittance, sSkyLinear),
                    TransmittanceUv(kGroundRadiusKm + 0.25, max(sunDir.y, 0.0))).rgb;
                skyColor += sunTrans * discMask * max(pc.sunIntensity, 1.0) * 14.0 *
                            smoothstep(-0.03, 0.015, dir.y);
            }
        }
    } else if (pc.skyMode > 0.5) {
        skyColor = texture(sampler2D(tSkyEnv, sSkyLinear), DirToEquirectUv(dir)).rgb;
    } else {
        skyColor = EvalAnalyticalSky(dir, sunDir, max(pc.sunIntensity, 1.0));
    }

    if (pc.cloudBlend > 0.01) {
        vec4 cloud = texture(sampler2D(tVolClouds, sSkyLinear), inUv);
        if (debugMode == 18u) {
            // Isolated Clouds diagnostic visualization (Reinhard-mapped cloud radiance over navy sky)
            float opacity = clamp(1.0 - cloud.a, 0.0, 1.0);
            vec3 mappedCloud = cloud.rgb / (vec3(1.0) + cloud.rgb);
            vec3 vis = mix(vec3(0.03, 0.06, 0.14), mappedCloud * 1.15 + vec3(0.05, 0.07, 0.12), opacity);
            outHdrColor = vec4(clamp(vis, 0.0, 1.0), 1.0);
            return;
        }
        skyColor = skyColor * mix(1.0, clamp(cloud.a, 0.0, 1.0), pc.cloudBlend) +
                   cloud.rgb * pc.cloudBlend;
    } else if (debugMode == 18u) {
        outHdrColor = vec4(clamp(skyColor * 0.45, 0.0, 1.0), 1.0);
        return;
    }

    outHdrColor = vec4(max(skyColor * max(pc.exposure, 0.01), vec3(0.0)), 1.0);
}
