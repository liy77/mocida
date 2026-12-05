#include "D3D12_Shader_Common.hlsli"

struct VertexShaderInput
{
    float3 pos : POSITION;
    float2 tex : TEXCOORD0;
    float4 color : COLOR0;
};

struct VertexShaderOutput
{
    float4 pos : SV_POSITION;
    float2 tex : TEXCOORD0;
    float4 color : COLOR0;
};

[RootSignature(ColorRS)]
VertexShaderOutput mainColor(VertexShaderInput input)
{
    VertexShaderOutput output;
    float4 pos = float4(input.pos, 1.0f);

    // Transform the vertex position into projected space.
    pos = mul(pos, model);
    pos = mul(pos, projectionAndView);
    output.pos = pos;

    // Pass through texture coordinates and color values without transformation
    output.tex = input.tex;
    output.color = input.color;

    return output;
}

[RootSignature(TextureRS)]
VertexShaderOutput mainTexture(VertexShaderInput input)
{
    return mainColor(input);
}

[RootSignature(AdvancedRS)]
VertexShaderOutput mainAdvanced(VertexShaderInput input)
{
    return mainColor(input);
}

struct PbrVertexShaderInput
{
    float3 pos : POSITION;
    float2 tex : TEXCOORD0;
    float4 color : COLOR0;
    float3 normal : NORMAL0;
    float4 tangent : TANGENT0;
    float4 material : COLOR1;
};

struct PbrVertexShaderOutput
{
    float4 pos : SV_POSITION;
    float2 tex : TEXCOORD0;
    float4 color : COLOR0;
    float3 normal : NORMAL0;
    float4 tangent : TANGENT0;
    float4 material : COLOR1;
};

[RootSignature(AdvancedRS)]
PbrVertexShaderOutput mainPBR(PbrVertexShaderInput input)
{
    PbrVertexShaderOutput output;
    float4 pos = float4(input.pos, 1.0f);
    pos = mul(pos, model);
    pos = mul(pos, projectionAndView);
    output.pos = pos;
    output.tex = input.tex;
    output.color = input.color;
    output.normal = input.normal;
    output.tangent = input.tangent;
    output.material = input.material;
    return output;
}
