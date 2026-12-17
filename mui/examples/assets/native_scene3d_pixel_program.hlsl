float3 nativeColor(float3 color, float amount) {
    return lerp(color, color.bgr, amount);
}

float3 mocidaCustomPixel(float3 color, float2 uv, float alpha) {
    float amount = 0.0;
    [unroll] for (uint layer = 0; layer < 4; ++layer) {
        amount += 0.25;
    }
    return nativeColor(color, amount);
}
