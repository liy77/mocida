#version 450
layout(set=2, binding=0) uniform sampler2D colorTex;
layout(set=2, binding=1) uniform sampler2D bloomTex;
layout(set=3, binding=0) uniform Params {
  vec4 u; /* x=intensity */
};
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;
void main() {
  vec2 suv = vec2(vUV.x, 1.0 - vUV.y);
  vec3 base = texture(colorTex, suv).rgb;
  vec3 bloom = texture(bloomTex, suv).rgb;
  outColor = vec4(clamp(base + bloom * u.x, 0.0, 1.0), 1.0);
}
