#version 450
layout(location=0) out vec2 vUV;
void main() {
  /* Fullscreen triangle: vertex id 0/1/2 → clip corners covering NDC. */
  vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
  vUV = pos; // The oversized triangle spans two screen widths and heights.
  gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
