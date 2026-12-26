#version 450
#extension GL_GOOGLE_include_directive : require
#include "virtual_shadow.glsl"
layout(set=2, binding=0) uniform sampler2D albedoAtlas;
layout(set=2, binding=1) uniform sampler2D lightmapAtlas;
layout(set=2, binding=2) uniform sampler3D voxelGI;
layout(set=2, binding=3) uniform samplerCube reflectionCube;
layout(set=2, binding=4) uniform sampler2D shadowMap;
layout(set=3, binding=0) uniform Frame {
  vec4 uCam;         /* xyz eye, w light0 intensity */
  vec4 uMode;        /* x fpsMode, y motionDebug, z daylight, w light1 */
  vec4 uExtra;       /* x light5, y light6, z giEnergy, w lightmapEnergy */
  vec4 uVoxelOrigin; /* xyz origin, w voxelSize */
  vec4 uProbePos;    /* xyz, w intensity */
  vec4 uProbeTint;   /* rgb, w radius */
  vec4 uLightDir;    /* xyz dir to light (from surface), w shadowStrength */
  vec4 uShadow;      /* xyz origin, w extent */
  vec4 uPad;
  vec4 vsmLight;
  vec4 vsmVolume;
  uvec4 vsmTable[20];
  vec4 rayInfo;
  vec4 rayNodes[958];
  vec4 impacts[4];
};
#include "ray_scene.glsl"

layout(location=0) in vec3 vColor;
layout(location=1) in vec2 vUV;
layout(location=2) in vec4 vAlbedoTile;
layout(location=3) in vec4 vNormalTile;
layout(location=4) in vec3 vWorld;
layout(location=5) in vec3 vSmoothN;
layout(location=6) in vec2 vMotion;
layout(location=7) in vec2 vUV2;
layout(location=8) in vec2 vMetalRough;

layout(location=0) out vec4 outColor;
layout(location=1) out vec4 outNormalMR;
layout(location=2) out float outDepth;
layout(location=3) out vec4 outRoughMotion;

vec2 tileUV(vec4 tile, vec2 uv) {
  float u0 = tile.x, v0 = tile.y;
  float u1 = abs(tile.z), v1 = abs(tile.w);
  return vec2(mix(u0, u1, fract(uv.x)), mix(v0, v1, fract(uv.y)));
}

float distributionGGX(float NdotH, float rough) {
  float a = rough * rough;
  float a2 = a * a;
  float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
  return a2 / max(3.14159265 * d * d, 1e-5);
}

vec2 shadowUV(vec3 world) {
  vec3 L = normalize(uLightDir.xyz);
  vec3 up = abs(L.y) > 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
  vec3 r = normalize(cross(up, L));
  vec3 u = cross(L, r);
  vec3 rel = world - uShadow.xyz;
  float ext = max(uShadow.w, 1.0);
  return vec2(dot(rel, r), dot(rel, u)) / ext * 0.5 + 0.5;
}

float shadowDepth(vec3 world) {
  vec3 L = normalize(uLightDir.xyz);
  vec3 rel = world - uShadow.xyz;
  float ext = max(uShadow.w, 1.0);
  return clamp(dot(rel, -L) / (ext * 2.0) * 0.5 + 0.5, 0.0, 1.0);
}

/* 3×3 PCF against light-space depth map. */
float sampleShadowPCF(vec3 world) {
  float strength = clamp(uLightDir.w, 0.0, 1.0);
  if (strength < 0.001) return 1.0;
  vec2 uv = shadowUV(world);
  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return 1.0;
  float z = shadowDepth(world);
  float texel = 1.0 / 768.0;
  float shadow = 0.0;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      float d = texture(shadowMap, uv + vec2(float(x), float(y)) * texel).r;
      shadow += (z > d + 0.004) ? 0.0 : 1.0;
    }
  }
  shadow /= 9.0;
  return mix(1.0, shadow, strength);
}

void main() {
  vec2 uvA = tileUV(vAlbedoTile, vUV);
  vec3 albedo = texture(albedoAtlas, uvA).rgb;
  float texLuma = dot(albedo, vec3(0.299, 0.587, 0.114));
  if (texLuma < 0.97) {
    albedo = (albedo - vec3(0.5)) * 1.18 + vec3(0.5);
  }

  vec3 N = normalize(length(vSmoothN) > 1e-4 ? vSmoothN : vec3(0.0, 1.0, 0.0));
  if (abs(vNormalTile.z) > 1e-5 || abs(vNormalTile.w) > 1e-5) {
    vec3 nt = texture(albedoAtlas, tileUV(vNormalTile, vUV)).xyz * 2.0 - 1.0;
    N = normalize(N + nt * 0.35);
  }

  float metallic = clamp(vMetalRough.x, 0.0, 1.0);
  float packedMaterial = -vMetalRough.y - 1.0;
  float opacity = vMetalRough.y < 0.0 ? clamp(floor(packedMaterial) / 255.0, 0.0, 1.0) : 1.0;
  float roughness = clamp(vMetalRough.y < 0.0 ? fract(packedMaterial) * 2.0 : vMetalRough.y, 0.04, 1.0);

  vec3 V = normalize(uCam.xyz - vWorld);
  vec3 L = normalize(length(uLightDir.xyz) > 1e-4 ? -uLightDir.xyz : vec3(0.35, -1.0, 0.25));
  vec3 H = normalize(V + L);
  float NdotL = max(dot(N, L), 0.0);
  float NdotV = max(dot(N, V), 0.0);
  float NdotH = max(dot(N, H), 0.0);

  vec3 F0 = mix(vec3(0.04), albedo, metallic);
  float D = distributionGGX(NdotH, roughness);
  float G = min(1.0, 2.0 * NdotL * NdotV / max(NdotL + NdotV, 1e-4));
  vec3 F = F0 + (1.0 - F0) * pow(1.0 - max(dot(H, V), 0.0), 5.0);
  vec3 spec = D * G * F / max(4.0 * NdotV * NdotL, 1e-4);
  vec3 diffuse = (1.0 - metallic) * albedo / 3.14159265;
  float sh = vsmVolume.w > 0.0
      ? vsmVisibility(shadowMap, vWorld, vsmLight, vsmVolume, vsmTable)
      : sampleShadowPCF(vWorld);
  vec3 direct = (diffuse + spec) * max(uCam.w, 0.35) * NdotL * sh;

  vec3 lit = vColor * 0.55 + direct;

  vec3 lm = texture(lightmapAtlas, vUV2).rgb;
  float lmE = max(uExtra.w, 0.0);
  if (lmE > 0.001) {
    lit *= mix(vec3(1.0), max(lm, vec3(0.04)), clamp(lmE, 0.0, 1.5));
  }

  /* SDFGI cone: alpha = normalized distance to solid (0 solid, 1 far). */
  float giE = max(uExtra.z, 0.0);
  if (giE > 0.001 && uVoxelOrigin.w > 1e-4) {
    vec3 acc = vec3(0.0);
    float wsum = 0.0;
    vec3 dir = N;
    float t = 0.35;
    for (int i = 0; i < 8; ++i) {
      vec3 p = vWorld + dir * (t * uVoxelOrigin.w);
      vec3 uvw = (p - uVoxelOrigin.xyz) / (uVoxelOrigin.w * 32.0);
      if (any(lessThan(uvw, vec3(0.0))) || any(greaterThan(uvw, vec3(1.0)))) break;
      vec4 s = texture(voxelGI, uvw);
      float sdf = s.a; /* 0 solid */
      float w = (1.0 / (1.0 + float(i))) * mix(0.15, 1.0, sdf);
      acc += s.rgb * w;
      wsum += w;
      t += max(0.35, sdf * 2.5);
      if (sdf < 0.08) break;
    }
    if (wsum > 1e-4) lit += (acc / wsum) * giE;
  }

  if (uProbePos.w > 0.001 && uProbeTint.w > 0.5) {
    vec3 R = reflect(-V, N);
    vec3 cube = texture(reflectionCube, R).rgb;
    float fall = 1.0 - clamp(distance(vWorld, uProbePos.xyz) / max(uProbeTint.w, 1.0), 0.0, 1.0);
    float specW = mix(0.15, 0.75, metallic) * (1.0 - roughness);
    lit = mix(lit, cube * uProbeTint.rgb, fall * uProbePos.w * specW);
  }

  if (rayInfo.x > 0. && roughness < .55) {
    float reach = 1e6;
    vec3 reflectionNormal = N;
    // Wet walkable surfaces can receive waves without deforming geometry.
    if (roughness < .19 && metallic < .1 && abs(N.y) > .94 && abs(vWorld.y-rayInfo.z)<12.) {
      for (int i=0; i<4; ++i) {
        float age = rayInfo.y - impacts[i].z;
        if (age < 0. || age > 1.12 || impacts[i].w <= 0.) continue;
        vec2 radial = vWorld.xz-impacts[i].xy;
        float r = length(radial);
        float phase = r-6.-83.*age*sqrt(impacts[i].w);
        float slope = .083*sin(phase*.55)*exp(-phase*phase*.003)*(1.-smoothstep(.02,1.12,age));
        reflectionNormal.xz += radial/max(r,1.) * slope * impacts[i].w;
      }
      reflectionNormal = normalize(reflectionNormal);
    }
    vec4 hit = traceWorld(vWorld + N*.002, reflect(-V,reflectionNormal), reach);
    if (hit.w > 0.) {
      // Generic tags encode RGB888. Projects can supply their own hit shader.
      uint rgb = uint(hit.w);
      vec3 reflected = vec3((rgb>>16u)&255u, (rgb>>8u)&255u, rgb&255u) / 255.;
      vec3 fresnel = F0 + (1.-F0)*pow(1.-clamp(NdotV,0.,1.),5.);
      lit = mix(lit, reflected, fresnel*(1.-smoothstep(.05,.55,roughness)));
    }
  }

  outColor = vec4(clamp(lit * mix(albedo, vec3(1.0), metallic * 0.15), 0.0, 1.0), opacity);
  outNormalMR = vec4(N * 0.5 + 0.5, metallic);
  outDepth = gl_FragCoord.z;
  outRoughMotion = vec4(roughness, sh, vMotion.x * 0.5 + 0.5, vMotion.y * 0.5 + 0.5);
}
