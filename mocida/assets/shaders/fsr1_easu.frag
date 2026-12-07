#version 450
/* FSR 1 EASU-lite: edge-aware spatial upscale (AMD FSR1-inspired, not binary SDK). */
layout(set=2, binding=0) uniform sampler2D srcTex;
layout(set=3, binding=0) uniform Params { vec4 u; }; /* rw,rh,w,h */
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;

void main() {
  vec2 suv = vec2(vUV.x, 1.0 - vUV.y);
  vec2 invSrc = 1.0 / max(u.xy, vec2(1.0));
  vec3 c = texture(srcTex, suv).rgb;
  vec3 n = texture(srcTex, suv + vec2(0.0, -invSrc.y)).rgb;
  vec3 s = texture(srcTex, suv + vec2(0.0,  invSrc.y)).rgb;
  vec3 e = texture(srcTex, suv + vec2( invSrc.x, 0.0)).rgb;
  vec3 w = texture(srcTex, suv + vec2(-invSrc.x, 0.0)).rgb;
  float ln = dot(abs(n - c), vec3(0.333));
  float ls = dot(abs(s - c), vec3(0.333));
  float le = dot(abs(e - c), vec3(0.333));
  float lw = dot(abs(w - c), vec3(0.333));
  float edge = clamp(max(max(ln, ls), max(le, lw)) * 4.0, 0.0, 1.0);
  vec3 blur = (c + n + s + e + w) * 0.2;
  /* Sharpen along low-edge regions, preserve highs. */
  outColor = vec4(mix(c * 1.05 - blur * 0.05, c, edge), 1.0);
}
