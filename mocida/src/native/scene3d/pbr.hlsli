// Shared Shader Model 5.1 / SPIR-V helpers for direct-light
// metallic-roughness PBR. Material RGB and all radiance inputs are linear.
// These helpers do not choose GPU resource formats, alpha coverage,
// shadows, indirect occlusion, or environment maps.
#ifndef MOCIDA_NATIVE_PBR_HLSLI
#define MOCIDA_NATIVE_PBR_HLSLI

static const float MocidaPbrPi = 3.14159265358979323846;

float MocidaSrgbChannelToLinear(float value) {
    value = saturate(value);
    return value <= 0.04045 ? value / 12.92 :
        pow((value + 0.055) / 1.055, 2.4);
}

float3 MocidaSrgbToLinear(float3 color) {
    return float3(MocidaSrgbChannelToLinear(color.r),
                  MocidaSrgbChannelToLinear(color.g),
                  MocidaSrgbChannelToLinear(color.b));
}

float MocidaLinearChannelToSrgb(float value) {
    // The native output is RGBA8 UNORM. Tone map HDR values first if desired.
    value = saturate(value);
    return value <= 0.0031308 ? value * 12.92 :
        1.055 * pow(value, 1.0 / 2.4) - 0.055;
}

float3 MocidaLinearToSrgb(float3 color) {
    return float3(MocidaLinearChannelToSrgb(color.r),
                  MocidaLinearChannelToSrgb(color.g),
                  MocidaLinearChannelToSrgb(color.b));
}

float3 MocidaPbrTonemap(float3 color) {
    // Per-channel Reinhard. Optional, and deliberately not used by legacy draws.
    color = clamp(color, 0.0, 65504.0);
    return color / (1.0 + color);
}

float3 MocidaPbrUnit(float3 direction) {
    // Scale before taking the norm to avoid overflowing long world-space
    // position deltas or underflowing normals of very small triangles.
    float largest = max(max(abs(direction.x), abs(direction.y)), abs(direction.z));
    if (!(largest > 0.0) || !isfinite(largest) || any(!isfinite(direction))) {
        return float3(0.0, 0.0, 0.0);
    }
    direction /= largest;
    return direction * rsqrt(dot(direction, direction));
}

float MocidaPbrPow5(float unit) {
    float sq = unit * unit;
    return sq * sq * unit;
}

float3 MocidaPbrFresnel(float3 f0, float cosine) {
    return f0 + (1.0 - f0) * MocidaPbrPow5(1.0 - saturate(cosine));
}

// glTF metallic-roughness channels are linear data: B is metallic, G is
// perceptual roughness. Do not apply sRGB transfer to either channel.
float2 MocidaPbrMetallicRoughness(float2 factors, float4 texel) {
    return saturate(factors * texel.bg);
}

// Convert a glTF tangent-space normal texel to world space. Pass ddx/ddy of
// world position and the normal-map UVs from the calling pixel shader.
// The cotangent frame preserves mirrored UV handedness; degenerate UVs or
// normals keep the original geometric normal rather than generating NaNs.
float3 MocidaPbrMappedNormal(float3 geometricNormal, float3 positionDx, float3 positionDy,
                             float2 uvDx, float2 uvDy, float3 texel, float strength) {
    float3 n = MocidaPbrUnit(geometricNormal);
    float uvMax = max(max(abs(uvDx.x), abs(uvDx.y)), max(abs(uvDy.x), abs(uvDy.y)));
    if (!(uvMax > 0.0) || !isfinite(uvMax) || !any(n != 0.0)) return n;
    uvDx /= uvMax;
    uvDy /= uvMax;
    float determinant = uvDx.x * uvDy.y - uvDx.y * uvDy.x;
    if (abs(determinant) < 1e-6 || !isfinite(determinant)) return n;
    float mirror = determinant < 0.0 ? -1.0 : 1.0;
    float3 tangent = MocidaPbrUnit(mirror * (positionDx * uvDy.y - positionDy * uvDx.y));
    tangent = MocidaPbrUnit(tangent - n * dot(n, tangent));
    float3 bitangentUv = MocidaPbrUnit(mirror * (positionDy * uvDx.x - positionDx * uvDy.x));
    if (!any(tangent != 0.0) || !any(bitangentUv != 0.0)) return n;
    float3 bitangent = cross(n, tangent);
    bitangent *= dot(bitangent, bitangentUv) < 0.0 ? -1.0 : 1.0;
    float3 local = saturate(texel) * 2.0 - 1.0;
    local.xy *= max(strength, 0.0);
    float3 mapped = MocidaPbrUnit(tangent * local.x + bitangent * local.y + n * local.z);
    return any(mapped != 0.0) ? mapped : n;
}

// Directions point from the surface to the eye/light. The geometric normal
// must face out of the surface; caller may flip it for double-sided materials.
// ambientRadiance is a uniform hemispherical approximation, not prefiltered
// IBL. lightRadiance may be zero for a directional light occluded by a shadow.
float3 MocidaPbrDirectionalOccluded(float3 baseColorLinear, float metallic, float roughness,
                                    float3 normal, float3 viewDirection, float3 toLight,
                                    float3 lightRadiance, float3 ambientRadiance,
                                    float indirectVisibility) {
    float3 baseColor = saturate(baseColorLinear);
    metallic = saturate(metallic);
    // A finite-width lobe avoids resolution-dependent singularities on mirrors.
    roughness = clamp(roughness, 0.045, 1.0);
    float3 n = MocidaPbrUnit(normal);
    float3 v = MocidaPbrUnit(viewDirection);
    float3 l = MocidaPbrUnit(toLight);
    float noV = saturate(dot(n, v));
    float noL = saturate(dot(n, l));
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);

    float3 ambientFresnel = f0 + (max((1.0 - roughness).xxx, f0) - f0) *
                               MocidaPbrPow5(1.0 - noV);
    float3 ambientDiffuse = (1.0 - ambientFresnel) * (1.0 - metallic) * baseColor;
    float3 ambientSpecular = ambientFresnel * (1.0 - 0.5 * roughness);
    // The occlusion texture affects indirect lighting, not direct light.
    float3 ambient = max(ambientRadiance, 0.0) * (ambientDiffuse + ambientSpecular) *
                     saturate(indirectVisibility);

    if (noL <= 0.0 || noV <= 0.0) return ambient;
    float3 h = MocidaPbrUnit(v + l);
    float noH = saturate(dot(n, h));
    float voH = saturate(dot(v, h));
    float alpha = roughness * roughness;
    float alphaSquared = alpha * alpha;
    float noHSquared = noH * noH;

    // GGX distribution, evaluated in this form to avoid cancellation
    // when a smooth surface is viewed along a perfect mirror direction.
    float dTerm = (1.0 - noHSquared) + noHSquared * alphaSquared;
    float distribution = alphaSquared / (MocidaPbrPi * dTerm * dTerm);

    // Height-correlated Smith visibility (already includes 1 / (4 NoV NoL)).
    float smithV = noL * sqrt(noV * noV * (1.0 - alphaSquared) + alphaSquared);
    float smithL = noV * sqrt(noL * noL * (1.0 - alphaSquared) + alphaSquared);
    float visibility = 0.5 / max(smithV + smithL, 1e-6);

    float3 f = MocidaPbrFresnel(f0, voH);
    float3 diffuse = (1.0 - f) * (1.0 - metallic) * baseColor / MocidaPbrPi;
    float3 specular = distribution * visibility * f;
    return ambient + (diffuse + specular) * max(lightRadiance, 0.0) * noL;
}

float3 MocidaPbrDirectional(float3 baseColorLinear, float metallic, float roughness,
                            float3 normal, float3 viewDirection, float3 toLight,
                            float3 lightRadiance, float3 ambientRadiance) {
    return MocidaPbrDirectionalOccluded(baseColorLinear, metallic, roughness, normal,
                                       viewDirection, toLight, lightRadiance, ambientRadiance, 1.0);
}

#endif
