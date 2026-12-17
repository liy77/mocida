#include <metal_stdlib>
using namespace metal;

// UINative3DVertex is a tightly packed C array, not two aligned float3s.
struct MeshVertex {
    packed_float3 xyz;
    packed_float3 rgb;
    float2 uv;
};
static_assert(sizeof(MeshVertex) == 32, "Native vertex layout changed");

struct Camera { float4 right, down, depth, clipW; };
struct Varyings {
    float4 position [[position]];
    float3 shade;
    float2 uv;
};

vertex Varyings meshVertex(const device MeshVertex* vertices [[buffer(0)]],
                           constant Camera& camera [[buffer(1)]],
                           uint index [[vertex_id]]) {
    const float4 p = float4(float3(vertices[index].xyz), 1.0f);
    Varyings result;
    // Mocida +Y is down. Like D3D12, Metal maps +Y NDC to the top row
    // and clips homogeneous Z to [0, W]. Texture V needs no inversion.
    result.position = float4(dot(camera.right, p), -dot(camera.down, p),
                             dot(camera.depth, p), dot(camera.clipW, p));
    result.shade = float3(vertices[index].rgb);
    result.uv = vertices[index].uv;
    return result;
}

// Match ../mesh.hlsl: prelit opaque RGB and optional photographic albedo.
fragment float4 meshFragment(Varyings in [[stage_in]], texture2d<float> atlas [[texture(0)]]) {
    constexpr sampler linearClamp(coord::normalized, address::clamp_to_edge, filter::linear);
    float3 tex = atlas.sample(linearClamp, in.uv).rgb;
    const float3 weights(0.299f, 0.587f, 0.114f);
    const bool photo = dot(tex, weights) < 0.97f;
    if (photo) {
        tex = (tex - 0.5f) * 1.22f + 0.5f;
        tex = mix(float3(dot(tex, weights)), tex, 1.08f);
    }
    const float lift = clamp(dot(in.shade, float3(0.333f)) - 0.42f, 0.0f, 0.45f);
    float3 color = (in.shade + float3(-0.02f, 0.01f, 0.05f) * lift) * tex;
    if (photo) color = (color - 0.5f) * 1.02f + 0.5f;
    return float4(saturate(color), 1.0f);
}
