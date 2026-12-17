#include <metal_stdlib>
using namespace metal;

// UINative3DVertex is a tightly packed C array, not two aligned float3s.
struct MeshVertex {
    packed_float3 xyz;
    packed_float3 rgb;
    float2 uv;
};
static_assert(sizeof(MeshVertex) == 32, "Native vertex layout changed");

// Must match the four projection rows and per-draw material constants in
// backend.hpp. float4 keeps the byte layout identical on CPU and GPU.
struct DrawUniforms {
    float4 right, down, depth, clipW;
    float4 controls; // opacity, alpha cutoff, alpha mode, ignore texture alpha
    float4 anchor;   // world origin, billboard mode
    float4 scale;    // projected offsets for local sprite XY
    float2 material; // reserved on Metal
    uint2 repeatRect; // packed XY origin and WH extent in atlas texels
};
static_assert(sizeof(DrawUniforms) == 128, "Native draw uniform layout changed");
struct Varyings {
    float4 position [[position]];
    float3 shade;
    float2 uv;
};

vertex Varyings meshVertex(const device MeshVertex* vertices [[buffer(0)]],
                           constant DrawUniforms& draw [[buffer(1)]],
                           uint index [[vertex_id]]) {
    const float3 xyz = float3(vertices[index].xyz);
    const float4 p = float4(draw.anchor.w != 0.0f ? draw.anchor.xyz : xyz, 1.0f);
    Varyings result;
    result.position = float4(dot(draw.right, p), dot(draw.down, p),
                             dot(draw.depth, p), dot(draw.clipW, p));
    if (draw.anchor.w != 0.0f) {
        result.position.x += xyz.x * draw.scale.x;
        if (draw.anchor.w == 2.0f)
            result.position += xyz.y * float4(draw.right.y, draw.down.y, draw.depth.y, draw.clipW.y);
        else
            result.position.y += xyz.y * draw.scale.y;
    }
    // Mocida +Y is down. Like D3D12, Metal maps +Y NDC to the top row
    // and clips homogeneous Z to [0, W]. Texture V needs no inversion.
    result.position.y = -result.position.y;
    result.shade = float3(vertices[index].rgb);
    result.uv = vertices[index].uv;
    return result;
}

// Match ../mesh.hlsl: prelit RGB and optional photographic albedo. Legacy
// draws ignore texture alpha; only material draws opt in to masking/blend.
fragment float4 meshFragment(Varyings in [[stage_in]], texture2d<float> atlas [[texture(0)]],
                             constant DrawUniforms& draw [[buffer(1)]]) {
    constexpr sampler linearClamp(coord::normalized, address::clamp_to_edge, filter::linear);
    float2 atlasUV = in.uv;
    const uint packedExtent = draw.repeatRect.y;
    if (packedExtent != 0u) {
        const uint packedOrigin = draw.repeatRect.x;
        const float2 origin(packedOrigin & 65535u, packedOrigin >> 16u);
        const float2 size(packedExtent & 65535u, packedExtent >> 16u);
        // Periodic gutters retain bilinear continuity at the repeat seams.
        atlasUV = (origin + fract(in.uv) * size) / float2(atlas.get_width(), atlas.get_height());
    }
    const float4 sample = atlas.sample(linearClamp, atlasUV);
    const float alpha = saturate((draw.controls.w == 1.0f ? 1.0f : sample.a) * draw.controls.x);
    if (draw.controls.z == 1.0f && alpha < draw.controls.y)
        discard_fragment();
    float3 tex = sample.rgb;
    const float3 weights(0.299f, 0.587f, 0.114f);
    const bool photo = dot(tex, weights) < 0.97f;
    if (photo) {
        tex = (tex - 0.5f) * 1.22f + 0.5f;
        tex = mix(float3(dot(tex, weights)), tex, 1.08f);
    }
    const float lift = clamp(dot(in.shade, float3(0.333f)) - 0.42f, 0.0f, 0.45f);
    float3 color = (in.shade + float3(-0.02f, 0.01f, 0.05f) * lift) * tex;
    if (photo) color = (color - 0.5f) * 1.02f + 0.5f;
    return float4(saturate(color), draw.controls.z == 2.0f ? alpha : 1.0f);
}
