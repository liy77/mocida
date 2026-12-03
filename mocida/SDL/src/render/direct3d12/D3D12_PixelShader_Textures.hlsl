
#include "D3D12_PixelShader_Common.hlsli"

[RootSignature(TextureRS)]
float4 main(PixelShaderInput input) : SV_TARGET
{
    float4 texel = texture0.Sample(sampler0, input.tex);
    // The RGB shader reuses the YUV offset for the viewport's alpha test.
    if (Yoffset.y != 0.0) {
        clip(texel.a - Yoffset.x);
        texel.a = 1.0;
    }
    return GetOutputColor(texel) * input.color;
}
