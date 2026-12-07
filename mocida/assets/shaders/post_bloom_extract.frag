#version 450
layout(set=2, binding=0) uniform sampler2D colorTex;
layout(set=3, binding=0) uniform Params {
  vec4 u; /* x=threshold y=intensity z=invW w=invH */
};
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;
void main() {
  vec2 suv = vec2(vUV.x, 1.0 - vUV.y);
  vec3 c = texture(colorTex, suv).rgb;
  float luma = dot(c, vec3(0.299, 0.587, 0.114));
  float t = max(luma - u.x, 0.0);
  outColor = vec4(c * t * u.y, 1.0);
}
