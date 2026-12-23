cbuffer View : register(b0) { float4 rows[4]; };
struct Out {
    float4 position : SV_Position;
    float3 shade : COLOR0;
    float2 uv : TEXCOORD0;
};
Out vertMain(float3 xyz : POSITION, float3 rgb : COLOR0, float2 uv : TEXCOORD0) {
    Out result;
    float4 p = float4(xyz,1);
    result.position = float4(dot(rows[0],p),-dot(rows[1],p),dot(rows[2],p),dot(rows[3],p));
    result.shade = rgb;
    result.uv = xyz.xy * .020;
    return result;
}
float4 fragMain(Out i) : SV_Target {
    float2 uv = i.uv;
    float wave = sin(uv.y*2.8 + sin(uv.x*2.3)*0.7 + uv.x*.25);
    float rim = pow(max(0.,wave),12.);
    float3 shade = i.shade*(.81+.16*wave)+float3(.28,.27,.19)*rim;
    return float4(shade,1);
}
