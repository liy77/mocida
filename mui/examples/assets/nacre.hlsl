cbuffer Params:register(b1) {float4 fx[30];};
Texture2D<float4> image:register(t0);
SamplerState linearClamp:register(s0);
float4 finish(float4 position:SV_Position, float2 uv:TEXCOORD0):SV_Target {
    float3 rgb=image.Sample(linearClamp,uv).rgb;
    float k=dot(rgb,float3(.2126,.7152,.0722));
    float3 tint=lerp(float3(.56,.84,1.28),float3(1.21,1.02,.8),k);
    return float4(lerp(rgb,rgb*tint,saturate(fx[1].z)),1.);
}
