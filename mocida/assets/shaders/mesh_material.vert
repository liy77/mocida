#version 450
layout(location=0) in vec3 inPos;
layout(location=1) in vec3 inColor;
layout(location=2) in vec2 inUV;
layout(location=3) in vec4 inAlbedoTile;
layout(location=4) in vec4 inNormalTile;
layout(location=5) in vec3 inWorld;
layout(location=6) in vec3 inPrevClip;
layout(location=7) in vec3 inSmoothN;
layout(location=8) in vec2 inUV2;
layout(location=9) in vec2 inMetalRough; /* x=metallic y=roughness */

layout(location=0) out vec3 vColor;
layout(location=1) out vec2 vUV;
layout(location=2) out vec4 vAlbedoTile;
layout(location=3) out vec4 vNormalTile;
layout(location=4) out vec3 vWorld;
layout(location=5) out vec3 vSmoothN;
layout(location=6) out vec2 vMotion;
layout(location=7) out vec2 vUV2;
layout(location=8) out vec2 vMetalRough;

void main() {
  vColor = inColor;
  vUV = inUV;
  vAlbedoTile = inAlbedoTile;
  vNormalTile = inNormalTile;
  vWorld = inWorld;
  vSmoothN = inSmoothN;
  vUV2 = inUV2;
  vMetalRough = inMetalRough;
  vec2 prev = inPrevClip.z > 1e-5 ? inPrevClip.xy / inPrevClip.z : inPos.xy;
  vMotion = inPos.xy - prev;
  // The Scene3D VSM stream supplies -viewDistance in place of NDC depth.
  // Reconstruct W so world position and UVs follow the projected triangle.
  float w = -inPos.z;
  gl_Position = w > 0.0 ? vec4(inPos.xy * w, w - 1.0, w) : vec4(inPos, 1.0);
}
