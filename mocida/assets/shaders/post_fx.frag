#version 450
/* Post on G-buffer: SSAO/SSR use depth+normal+rough; motion blur from roughMotion. */
layout(set=2, binding=0) uniform sampler2D colorTex;
layout(set=2, binding=1) uniform sampler2D depthTex;
layout(set=2, binding=2) uniform sampler2D lightmapTex;
layout(set=2, binding=3) uniform sampler2D normalTex;
layout(set=2, binding=4) uniform sampler2D roughMotionTex;
layout(set=3, binding=0) uniform PostParams {
  vec4 uTone;
  vec4 uFx;
  vec4 uFog;
  vec4 uProbe0;
  vec4 uProbe1;
  vec4 uDecal0;
  vec4 uDecal1;
  vec4 uCam;
  vec4 uSize;
};
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;

float sampleDepth(vec2 uv) { return texture(depthTex, uv).r; }
vec3 sampleNormal(vec2 uv) { return normalize(texture(normalTex, uv).xyz * 2.0 - 1.0); }

vec3 tonemap(vec3 c, float exposure, float mode) {
  c *= max(exposure, 0.01);
  if (mode < 0.5) return clamp(c, 0.0, 1.0);
  if (mode < 1.5) return c / (c + vec3(1.0));
  c = max(c, vec3(0.0));
  return clamp((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
  vec2 suv = vec2(vUV.x, 1.0 - vUV.y);
  vec3 color = texture(colorTex, suv).rgb;
  float depth = sampleDepth(suv);
  float invW = uSize.z, invH = uSize.w;
  vec3 N = sampleNormal(suv);
  float metallic = texture(normalTex, suv).a;
  vec4 rm = texture(roughMotionTex, suv);
  float roughness = clamp(rm.r, 0.04, 1.0);
  vec2 motion = rm.ba * 2.0 - 1.0;

  float ssaoAmt = uTone.w;
  if (ssaoAmt > 0.001 && depth < 0.999) {
    float occ = 0.0, wsum = 0.0;
    const vec2 offs[8] = vec2[](
      vec2(-1.5,-0.5), vec2(1.5,0.5), vec2(-0.5,1.5), vec2(0.5,-1.5),
      vec2(-2.0,1.0), vec2(2.0,-1.0), vec2(1.0,2.0), vec2(-1.0,-2.0));
    for (int i = 0; i < 8; ++i) {
      vec2 o = offs[i] * vec2(invW, invH) * 2.5;
      float d = sampleDepth(suv + o);
      float diff = max(depth - d, 0.0);
      float w = 1.0 / (1.0 + diff * 40.0);
      occ += (diff > 0.002 ? 1.0 : 0.0) * w;
      wsum += w;
    }
    float ao = 1.0 - clamp(occ / max(wsum, 1e-3), 0.0, 1.0) * ssaoAmt;
    color *= mix(1.0, ao, 0.85);
  }

  /* SSR: roughness kills sharp reflections; metallic boosts fresnel. */
  float ssrAmt = uFx.x;
  if (ssrAmt > 0.001 && depth < 0.98 && roughness < 0.85) {
    vec3 V = normalize(vec3((suv.x * 2.0 - 1.0) * 0.7, -(suv.y * 2.0 - 1.0) * 0.7, 1.0));
    vec3 R = reflect(-V, N);
    float stepScale = mix(8.0, 3.0, roughness);
    vec2 dir = normalize(R.xy + vec2(1e-4)) * vec2(invW, -invH) * stepScale;
    vec3 refl = color;
    float march = 0.0;
    vec2 p = suv;
    int steps = int(mix(16.0, 6.0, roughness));
    for (int i = 0; i < 16; ++i) {
      if (i >= steps) break;
      p += dir * (1.0 + float(i) * 0.35);
      if (p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) break;
      float d = sampleDepth(p);
      if (d < depth - 0.008) {
        refl = texture(colorTex, p).rgb;
        march = 1.0 - float(i) / float(max(steps, 1));
        break;
      }
    }
    float fres = mix(0.08, 0.9, metallic) * (1.0 - roughness);
    color = mix(color, refl, ssrAmt * fres * march);
  }

  /* Camera motion blur from G-buffer motion vectors. */
  float motLen = length(motion);
  if (motLen > 0.002) {
    vec3 acc = color;
    float w = 1.0;
    vec2 dir = normalize(motion) * vec2(invW, invH) * clamp(motLen * 40.0, 0.5, 6.0);
    for (int i = 1; i <= 4; ++i) {
      float t = float(i) / 4.0;
      acc += texture(colorTex, suv + dir * t).rgb;
      acc += texture(colorTex, suv - dir * t).rgb;
      w += 2.0;
    }
    color = mix(color, acc / w, clamp(motLen * 8.0, 0.0, 0.65));
  }

  float fogD = uFog.a;
  if (fogD > 0.001) {
    color = mix(color, uFog.rgb, clamp(depth * fogD * 1.8, 0.0, 1.0));
  }

  if (uProbe0.w > 0.5 && uProbe1.a > 0.001) {
    vec2 ndc = suv * 2.0 - 1.0;
    float z = depth * max(uCam.w, 1.0);
    vec3 approx = uCam.xyz + vec3(ndc.x * z * 0.7, -ndc.y * z * 0.7, z);
    float fall = 1.0 - clamp(length(approx - uProbe0.xyz) / max(uProbe0.w, 1.0), 0.0, 1.0);
    color = mix(color, uProbe1.rgb, fall * uProbe1.a * 0.35 * (0.25 + metallic) * (1.0 - roughness * 0.5));
  }

  if (uFx.w > 0.001) {
    vec3 lm = texture(lightmapTex, suv).rgb;
    color = color * (1.0 + lm * uFx.w * 0.25) + vec3(0.06, 0.07, 0.08) * uFx.w;
  }

  if (uDecal0.w > 0.5 && uDecal1.a > 0.001) {
    vec2 ndc = suv * 2.0 - 1.0;
    float z = depth * max(uCam.w, 1.0);
    vec3 approx = uCam.xyz + vec3(ndc.x * z * 0.7, -ndc.y * z * 0.7, z);
    float fall = 1.0 - clamp(length(approx - uDecal0.xyz) / max(uDecal0.w, 1.0), 0.0, 1.0);
    color = mix(color, uDecal1.rgb, fall * fall * uDecal1.a);
  }

  float dofN = uFx.y, dofF = uFx.z, farZ = max(uCam.w, 1.0), viewZ = depth * farZ;
  float blur = 0.0;
  if (dofF > 1.0 && viewZ > dofF) blur = clamp((viewZ - dofF) / dofF, 0.0, 1.0);
  if (dofN > 1.0 && viewZ < dofN) blur = max(blur, clamp((dofN - viewZ) / dofN, 0.0, 1.0));
  if (blur > 0.01) {
    vec3 acc = color; float w = 1.0;
    for (int i = 1; i <= 4; ++i) {
      float s = float(i) * blur * 2.0;
      vec2 o = vec2(invW, invH) * s;
      acc += texture(colorTex, suv + vec2(o.x, 0.0)).rgb;
      acc += texture(colorTex, suv - vec2(o.x, 0.0)).rgb;
      acc += texture(colorTex, suv + vec2(0.0, o.y)).rgb;
      acc += texture(colorTex, suv - vec2(0.0, o.y)).rgb;
      w += 4.0;
    }
    color = mix(color, acc / w, blur);
  }

  color = tonemap(color, uTone.x, uTone.y);
  outColor = vec4(color, 1.0);
}
