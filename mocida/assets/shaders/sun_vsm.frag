#version 450
layout(location=0) out float lightDepth;
void main() {
    lightDepth=gl_FragCoord.z;
}
