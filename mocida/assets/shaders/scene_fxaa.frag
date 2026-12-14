#version 450
layout(location = 0) in vec2 vUV;
layout(set = 2, binding = 0) uniform sampler2D sceneColor;
layout(set = 3, binding = 0, std140) uniform Screen { vec4 config; };
layout(location = 0) out vec4 fragment;

vec3 colorAt(vec2 uv, vec2 texel) {
    vec2 halfTexel = texel * 0.5;
    return textureLod(sceneColor, clamp(uv, halfTexel, 1.0 - halfTexel), 0.0).rgb;
}

float luma(vec3 color) {
    return dot(color, vec3(0.299, 0.587, 0.114));
}

void main() {
    vec2 texel = config.xy;
    vec2 uv = vec2(vUV.x, 1.0 - vUV.y);
    vec3 center = colorAt(uv, texel);
    float middle = luma(center);
    // Contrast rejection and subpixel smoothing follow the FXAA approach
    // used by Godot. Only the 3D color buffer is sampled, before MUI.
    vec2 dx = vec2(texel.x, 0.0), dy = vec2(0.0, texel.y);
    vec4 crossLuma = vec4(luma(colorAt(uv - dx, texel)), luma(colorAt(uv + dx, texel)),
                         luma(colorAt(uv - dy, texel)), luma(colorAt(uv + dy, texel)));
    vec2 lo = min(crossLuma.xy, crossLuma.zw);
    vec2 hi = max(crossLuma.xy, crossLuma.zw);
    float peak = max(middle, max(hi.x, hi.y));
    float span = peak - min(middle, min(lo.x, lo.y));
    if (span < max(0.021, peak * 0.105)) {
        fragment = textureLod(sceneColor, uv, 0.0);
        return;
    }

    float nw = luma(colorAt(uv - dx - dy, texel));
    float ne = luma(colorAt(uv + dx - dy, texel));
    float sw = luma(colorAt(uv - dx + dy, texel));
    float se = luma(colorAt(uv + dx + dy, texel));
    // Compare curvature along both axes. A straight edge needs no blur.
    vec2 curvature = 2.0 * abs(crossLuma.xz + crossLuma.yw - 2.0 * middle)
        + abs(nw + vec2(ne, sw) - 2.0 * crossLuma.zx)
        + abs(se + vec2(sw, ne) - 2.0 * crossLuma.wy);
    bool vertical = curvature.x > curvature.y;
    vec2 pair = vertical ? crossLuma.xy : crossLuma.zw;
    bool positive = abs(pair.y - middle) > abs(pair.x - middle);
    float across = positive ? pair.y : pair.x;
    vec2 normalStep = (vertical ? dx : dy) * (positive ? 1.0 : -1.0);
    vec2 along = vertical ? dy : dx;
    vec2 edge = uv + normalStep * 0.5;
    float midpoint = (middle + across) * 0.5;
    float tolerance = max(0.006, abs(across - middle) * 0.24);
    // Search for the two ends of the edge. Unbroken lines stay centered.
    vec2 distances = vec2(18.0);
    vec2 ends = vec2(0.0);
    for (int i = 1; i <= 5; ++i) {
        float reach = float(i * (i + 1)) * 0.5;
        if (distances.x == 18.0) {
            ends.x = luma(colorAt(edge - reach * along, texel)) - midpoint;
            if (abs(ends.x) >= tolerance) distances.x = reach;
        }
        if (distances.y == 18.0) {
            ends.y = luma(colorAt(edge + reach * along, texel)) - midpoint;
            if (abs(ends.y) >= tolerance) distances.y = reach;
        }
        if (distances.x != 18.0 && distances.y != 18.0) break;
    }
    float side = distances.x < distances.y ? ends.x : ends.y;
    float shift = side * (middle - midpoint) < 0.0 ?
        0.5 * abs(distances.x - distances.y) / (distances.x + distances.y) : 0.0;
    float mean = (dot(crossLuma, vec4(2.0)) + nw + ne + sw + se) / 12.0;
    float detail = smoothstep(0.18, 0.90, abs(mean - middle) / span);
    shift = max(shift, 0.48 * detail * detail);
    fragment = textureLod(sceneColor, uv + shift * normalStep, 0.0);
}
