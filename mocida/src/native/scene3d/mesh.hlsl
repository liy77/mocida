// Shared HLSL for D3D12 (SM 5.1) and Vulkan (SPIR-V). Four explicit
// projection rows avoid compiler-specific matrix packing or transposition.
struct Camera { float4 right, down, depth, distance; };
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
    float4 p = float4(xyz, 1);
    output.position = float4(dot(camera.right, p), dot(camera.down, p),
                             dot(camera.depth, p), dot(camera.distance, p));
#ifndef MOCIDA_VK
    output.position.y = -output.position.y;
#endif
    output.shade = rgb;
    output.uv = uv;
    return output;
}

// Port of the existing mesh.frag white-atlas and photographic albedo paths.
// Opaque only: no alpha blend, G-buffer, motion, normal maps or VSM.
float4 fragMain(Varyings input) : SV_Target {
    float3 tex = atlas.Sample(linearClamp, input.uv).rgb;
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
    return float4(saturate(color), 1);
}
