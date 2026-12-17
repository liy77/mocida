// Shared HLSL for D3D12 (SM 5.1) and Vulkan (SPIR-V). Four explicit
// projection rows avoid compiler-specific matrix packing or transposition.
struct Camera { float4 right, down, depth, distance, controls, anchor, scale; };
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
    output.shade = rgb;
    output.uv = uv;
    return output;
}

// Port of the existing mesh.frag white-atlas and photographic albedo paths.
// No G-buffer, motion, normal maps or VSM.
float4 fragMain(Varyings input) : SV_Target {
    float4 sampleColor = atlas.Sample(linearClamp, input.uv);
    float alpha = saturate((camera.controls.w == 1.0 ? 1.0 : sampleColor.a) * camera.controls.x);
    if (camera.controls.z == 1.0) clip(alpha - camera.controls.y);
    if (camera.controls.z != 2.0) alpha = 1.0;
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
#ifdef MOCIDA_CUSTOM_PIXEL
    color = mocidaCustomPixel(saturate(color), input.uv, alpha);
#endif
    return float4(saturate(color), alpha);
}
