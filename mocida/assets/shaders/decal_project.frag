#version 450
/* Projective decal using depth + G-buffer normal (facing fade). */
layout(set=2, binding=0) uniform sampler2D colorTex;
layout(set=2, binding=1) uniform sampler2D depthTex;
layout(set=2, binding=2) uniform sampler2D decalTex;
layout(set=2, binding=3) uniform sampler2D normalTex;
layout(set=3, binding=0) uniform Decal {
  vec4 uPosSize;
  vec4 uAxisX;
  vec4 uAxisY;
  vec4 uAxisZ;
  vec4 uColor;
  vec4 uCamFar;
  vec4 uSize;
};
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;

void main() {
  vec2 suv = vec2(vUV.x, 1.0 - vUV.y);
  vec3 base = texture(colorTex, suv).rgb;
  float depth = texture(depthTex, suv).r;
  if (depth >= 0.999 || uPosSize.w < 0.5) { outColor = vec4(base, 1.0); return; }
  vec2 ndc = suv * 2.0 - 1.0;
  float z = depth * max(uCamFar.w, 1.0);
  vec3 world = uCamFar.xyz + vec3(ndc.x * z * 0.7, -ndc.y * z * 0.7, z);
  vec3 local = world - uPosSize.xyz;
  vec3 ax = normalize(uAxisX.xyz), ay = normalize(uAxisY.xyz), az = normalize(uAxisZ.xyz);
  float lx = dot(local, ax), ly = dot(local, ay), lz = dot(local, az);
  float he = max(uPosSize.w, 1.0);
  if (abs(lx) > he || abs(ly) > he || abs(lz) > he * 0.35) {
    outColor = vec4(base, 1.0); return;
  }
  vec3 N = normalize(texture(normalTex, suv).xyz * 2.0 - 1.0);
  float facing = max(dot(N, -az), 0.0);
  if (facing < 0.05) { outColor = vec4(base, 1.0); return; }
  vec2 duv = vec2(lx, ly) / he * 0.5 + 0.5;
  vec4 dec = texture(decalTex, duv) * uColor;
  float fade = (1.0 - clamp(abs(lz) / (he * 0.35), 0.0, 1.0)) * facing;
  outColor = vec4(mix(base, dec.rgb, dec.a * fade), 1.0);
}
