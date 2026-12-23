@group(0) @binding(0) var<uniform> fx: array<vec4f,30>;
@group(0) @binding(1) var image: texture_2d<f32>;
@group(0) @binding(2) var linearClamp: sampler;
@fragment fn finish(@location(0) uv:vec2f)->@location(0) vec4f {
  let rgb=textureSample(image,linearClamp,uv).rgb;
  let k=dot(rgb,vec3f(.2126,.7152,.0722));
  let tint=mix(vec3f(.56,.84,1.28),vec3f(1.21,1.02,.8),k);
  return vec4f(mix(rgb,rgb*tint,saturate(fx[1].z)),1.);
}
