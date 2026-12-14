#version 450
layout(set=2, binding=0) uniform sampler2D albedoAtlas;
layout(location=0) in vec3 vColor;
layout(location=1) in vec2 vUV;
layout(location=0) out vec4 outColor;
layout(location=1) out float outDepth;
void main() {
  // The CPU packs translucent opacity into a negative atlas V, preserving
  // the fractional atlas coordinate without changing the vertex ABI.
  float packed = -vUV.y - 1.0;
  float alpha = vUV.y < 0.0 ? clamp(floor(packed) / 255.0, 0.0, 1.0) : 1.0;
  vec2 uv = vec2(vUV.x, vUV.y < 0.0 ? fract(packed) * 2.0 : vUV.y);
  vec3 tex = texture(albedoAtlas, uv).rgb;
  float texLuma = dot(tex, vec3(0.299, 0.587, 0.114));
  /* Micro-contrast for photo albedos only — skip on white atlas (flat plaster). */
  if (texLuma < 0.97) {
    tex = (tex - vec3(0.5)) * 1.22 + vec3(0.5);
    float luma = dot(tex, vec3(0.299, 0.587, 0.114));
    tex = mix(vec3(luma), tex, 1.08);
  }
  /* vColor carries CPU window-daylight shade (cool shaft, no electric lamps). */
  vec3 lit = vColor;
  float lift = clamp(dot(lit, vec3(0.333)) - 0.42, 0.0, 0.45);
  lit += vec3(-0.02, 0.01, 0.05) * lift;
  vec3 c = lit * tex;
  if (texLuma < 0.97) {
    c = (c - vec3(0.5)) * 1.02 + vec3(0.5);
  }
  c = clamp(c, 0.0, 1.0);
  outColor = vec4(c, alpha);
  outDepth = gl_FragCoord.z;
}
