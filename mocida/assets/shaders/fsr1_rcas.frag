#version 450
/* FSR 1 RCAS-lite: robust contrast-adaptive sharpen. */
layout(set=2, binding=0) uniform sampler2D srcTex;
layout(set=3, binding=0) uniform Params { vec4 u; }; /* sharpness, w, h, 0 */
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;

void main() {
  vec2 suv = vec2(vUV.x, 1.0 - vUV.y);
  vec2 inv = 1.0 / max(u.yz, vec2(1.0));
  float sharp = clamp(u.x, 0.0, 2.0);
  vec3 c = texture(srcTex, suv).rgb;
  vec3 n = texture(srcTex, suv + vec2(0.0, -inv.y)).rgb;
  vec3 s = texture(srcTex, suv + vec2(0.0,  inv.y)).rgb;
  vec3 e = texture(srcTex, suv + vec2( inv.x, 0.0)).rgb;
  vec3 w = texture(srcTex, suv + vec2(-inv.x, 0.0)).rgb;
  vec3 mn = min(c, min(min(n, s), min(e, w)));
  vec3 mx = max(c, max(max(n, s), max(e, w)));
  vec3 amp = clamp(min(mn, 1.0 - mx) / max(mx - mn, vec3(1e-4)), 0.0, 1.0);
  vec3 peak = c * 4.0 - (n + s + e + w);
  outColor = vec4(clamp(c + peak * amp * (0.2 * sharp), 0.0, 1.0), 1.0);
}
