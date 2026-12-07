#version 450
layout(set=2, binding=0) uniform sampler2D colorTex;
layout(set=3, binding=0) uniform Params {
  vec4 u; /* x=dirX y=dirY z=invW w=invH */
};
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;
void main() {
  vec2 suv = vec2(vUV.x, 1.0 - vUV.y);
  vec2 step = vec2(u.x * u.z, u.y * u.w);
  vec3 c = texture(colorTex, suv).rgb * 0.227027;
  c += texture(colorTex, suv + step * 1.384615).rgb * 0.316216;
  c += texture(colorTex, suv - step * 1.384615).rgb * 0.316216;
  c += texture(colorTex, suv + step * 3.230769).rgb * 0.070270;
  c += texture(colorTex, suv - step * 3.230769).rgb * 0.070270;
  outColor = vec4(c, 1.0);
}
