#version 450
// Color writes are masked. The built-in opaque pass has no alpha discards.
layout(location=0) out vec4 unusedColor;
void main() { unusedColor = vec4(0.0); }
