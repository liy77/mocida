// Shared HLSL for D3D12 (SM 5.1) and Vulkan (SPIR-V). Four explicit
// projection rows avoid compiler-specific matrix packing or transposition.
#include "pbr.hlsli"

// The last two words retain their integer bits across the C++ float-array
// uniform layout. The typed members also avoid any float-denormal handling.
struct Camera {
    float4 right, down, depth, distance, controls, anchor, scale;
    float2 material;
    uint2 repeatRect;
};
#ifdef MOCIDA_VK
[[vk::push_constant]] ConstantBuffer<Camera> camera;
[[vk::binding(0, 0)]] Texture2D<float4> atlas;
[[vk::binding(1, 0)]] SamplerState linearClamp;
#else
cbuffer View : register(b0) { Camera camera; };
Texture2D<float4> atlas : register(t0);
SamplerState linearClamp : register(s0);
#endif

struct Varyings {
    float4 position : SV_Position;
    float3 shade : COLOR0;
    float2 uv : TEXCOORD0;
    float3 world : TEXCOORD1;
};

Varyings vertMain(float3 xyz : POSITION, float3 rgb : COLOR0, float2 uv : TEXCOORD0) {
    Varyings output;
    bool billboard = camera.anchor.w > 0.5;
    float4 p = float4(billboard ? camera.anchor.xyz : xyz, 1);
    output.position = float4(dot(camera.right, p), dot(camera.down, p),
                             dot(camera.depth, p), dot(camera.distance, p));
    if (billboard) {
        output.position.x += xyz.x * camera.scale.x;
        if (camera.anchor.w > 1.5) {
            output.position += xyz.y * float4(camera.right.y, camera.down.y,
                                               camera.depth.y, camera.distance.y);
        } else {
            output.position.y += xyz.y * camera.scale.y;
        }
    }
#ifndef MOCIDA_VK
    output.position.y = -output.position.y;
#endif
#ifdef MOCIDA_CUSTOM_VERTEX_PROGRAM
    output.position = mocidaCustomVertex(output.position, xyz, rgb, uv);
#endif
    output.world = p.xyz;
    output.shade = rgb;
    output.uv = uv;
    return output;
}

float2 materialAtlasUV(float2 uv) {
    uint packedExtent = camera.repeatRect.y;
    if (packedExtent == 0u) return uv;
    uint packedOrigin = camera.repeatRect.x;
    uint width, height;
    atlas.GetDimensions(width, height);
    float2 origin = float2(packedOrigin & 65535u, packedOrigin >> 16u);
    float2 size = float2(packedExtent & 65535u, packedExtent >> 16u);
    // Periodic gutters supplied by the host allow bilinear sampling across
    // a wrapped edge without reaching adjacent atlas materials.
    return (origin + frac(uv) * size) / float2(width, height);
}

// Port of the existing mesh.frag white-atlas and photographic albedo paths.
// No G-buffer, motion, normal maps or VSM.
float4 fragMain(Varyings input) : SV_Target {
    float2 atlasUV = materialAtlasUV(input.uv);
    float4 sampleColor = atlas.Sample(linearClamp, atlasUV);
    float alpha = saturate((camera.controls.w == 1.0 ? 1.0 : sampleColor.a) * camera.controls.x);
    float3 tex = sampleColor.rgb;
    float3 weights = float3(0.299, 0.587, 0.114);
    bool photo = dot(tex, weights) < 0.97;
    if (photo) {
        tex = (tex - 0.5) * 1.22 + 0.5;
        float value = dot(tex, weights);
        tex = lerp(float3(value, value, value), tex, 1.08);
    }
    float lift = clamp(dot(input.shade, float3(0.333, 0.333, 0.333)) - 0.42, 0.0, 0.45);
    float3 color = (input.shade + float3(-0.02, 0.01, 0.05) * lift) * tex;
    if (photo) color = (color - 0.5) * 1.02 + 0.5;
    if (camera.scale.w > 0.5) {
        float3 viewDir = camera.anchor.xyz - input.world;
        float3 posDx = ddx(input.world), posDy = ddy(input.world);
        float3 normal = cross(posDx, posDy);
        if (dot(normal, viewDir) < 0.0) normal = -normal;
        uint maps = uint(camera.scale.y);
        float2 layer = float2(0.0, camera.scale.x);
        float2 factors = float2(camera.scale.z, saturate(camera.scale.w - 1.0));
        if (maps & 1u) {
            factors = MocidaPbrMetallicRoughness(factors, atlas.Sample(linearClamp, atlasUV + layer));
        }
        if (maps & 2u) {
            // Use the interpolated, unwrapped UV derivatives for the TBN.
            // Derivatives of atlasUV would jump at every repeat seam.
            normal = MocidaPbrMappedNormal(normal, posDx, posDy, ddx(input.uv), ddy(input.uv),
                atlas.Sample(linearClamp, atlasUV + 2.0 * layer).rgb, camera.material.x);
        }
        float ao = 1.0;
        if (maps & 4u) {
            ao = lerp(1.0, atlas.Sample(linearClamp, atlasUV + 3.0 * layer).r, camera.material.y);
        }
        float3 linearColor = MocidaPbrDirectionalOccluded(
            MocidaSrgbToLinear(sampleColor.rgb) * saturate(input.shade),
            factors.x, factors.y, normal, viewDir, float3(-0.4, -0.55, 0.72),
            float3(2.9, 2.7, 2.5), float3(0.10, 0.12, 0.14), ao);
        if (maps & 8u) {
            linearColor += MocidaSrgbToLinear(atlas.Sample(linearClamp, atlasUV + 4.0 * layer).rgb);
        }
        color = MocidaLinearToSrgb(MocidaPbrTonemap(linearColor));
    }
    if (camera.controls.z == 1.0) clip(alpha - camera.controls.y);
    if (camera.controls.z != 2.0) alpha = 1.0;
#if defined(MOCIDA_CUSTOM_PIXEL) || defined(MOCIDA_CUSTOM_PIXEL_PROGRAM)
    color = mocidaCustomPixel(saturate(color), input.uv, alpha);
#endif
    return float4(saturate(color), alpha);
}
