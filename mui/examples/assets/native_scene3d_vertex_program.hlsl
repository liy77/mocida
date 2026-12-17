// Offset the whole projected object by 8% of the viewport width.
float clipOffset(float clipW) {
    return 0.16 * clipW;
}

float4 mocidaCustomVertex(float4 clipPosition, float3 localPosition, float3 color, float2 uv) {
    clipPosition.x += clipOffset(clipPosition.w);
    return clipPosition;
}
