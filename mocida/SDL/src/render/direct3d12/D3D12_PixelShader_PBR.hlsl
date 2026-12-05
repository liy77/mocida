#include "D3D12_Shader_Common.hlsli"

Texture2D texture0 : register(t0); // albedo
Texture2D texture1 : register(t1); // metallic-roughness
Texture2D texture2 : register(t2); // normal
SamplerState sampler0 : register(s0);

cbuffer Constants : register(b1)
{
    float scRGB_output;
    float texture_type;   // 1 = has albedo
    float input_type;     // 1 = has MR, 2 = has normal (bit flags as floats)
    float color_scale;

    float tonemap_method; // unused
    float tonemap_factor1;
    float tonemap_factor2;
    float sdr_white_point;

    // Light + view packed into the YCbCr matrix slots (see D3D12_PixelShaderConstants).
    float4 light_dir_intensity; // xyz = L
    float4 light_color;         // rgb
    float4 view_dir;            // xyz
    float4 pad0;
};

struct PixelShaderInput
{
    float4 pos : SV_POSITION;
    float2 tex : TEXCOORD0;
    float4 color : COLOR0;
    float3 normal : NORMAL0;
    float4 tangent : TANGENT0;
    float4 material : COLOR1; // metal, rough, ao, shadow
};

static const float PI = 3.14159265;

float3 shade_pbr(float3 N, float3 V, float3 L, float3 albedo, float metallic, float roughness, float ao,
                 float3 lightRGB, float shadow)
{
    float NdL = saturate(dot(N, L));
    float3 H = normalize(V + L);
    float NdV = max(dot(N, V), 0.001);
    float NdH = saturate(dot(N, H));
    float VdH = saturate(dot(V, H));
    float a = max(roughness, 0.04);
    a *= a;
    float a2 = a * a;
    float denom = NdH * NdH * (a2 - 1.0) + 1.0;
    float D = a2 / max(PI * denom * denom, 1e-6);
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float3 F = F0 + (1.0 - F0) * pow(1.0 - VdH, 5.0);
    float k = pow(roughness + 1.0, 2.0) * 0.125;
    float G = (NdV / (NdV * (1.0 - k) + k)) * (NdL / (NdL * (1.0 - k) + k));
    float3 spec = (D * F * G) / max(4.0 * NdV * NdL, 1e-4);
    float3 kd = (1.0 - F) * (1.0 - metallic);
    float3 diff = kd * albedo / PI;
    float3 Lo = (diff + spec) * lightRGB * NdL * shadow;
    return Lo + albedo * ao * 0.22;
}

[RootSignature(AdvancedRS)]
float4 main(PixelShaderInput input) : SV_TARGET
{
    float3 albedo = input.color.rgb;
    float alpha = input.color.a;
    if (texture_type > 0.5) {
        float4 tex = texture0.Sample(sampler0, input.tex);
        albedo *= tex.rgb;
        alpha *= tex.a;
    }
    if (alpha < 0.001) discard;

    float metallic = input.material.x;
    float roughness = input.material.y;
    float ao = input.material.z;
    float shadow = input.material.w;

    if (input_type >= 1.0) {
        float4 mr = texture1.Sample(sampler0, input.tex);
        roughness = saturate(mr.g * roughness);
        metallic = saturate(mr.b * metallic);
        roughness = max(roughness, 0.04);
    }

    float3 N = normalize(input.normal);
    if (input_type >= 2.0) {
        float3 nTex = texture2.Sample(sampler0, input.tex).xyz * 2.0 - 1.0;
        float3 T = normalize(input.tangent.xyz);
        T = normalize(T - N * dot(N, T));
        float3 B = cross(N, T) * input.tangent.w;
        N = normalize(T * nTex.x + B * nTex.y + N * nTex.z);
    }

    float3 L = normalize(light_dir_intensity.xyz);
    float3 V = normalize(view_dir.xyz);
    float3 lightRGB = light_color.rgb * color_scale;
    float3 lit = shade_pbr(N, V, L, albedo, metallic, roughness, ao, lightRGB, shadow);
    return float4(saturate(lit), alpha);
}
