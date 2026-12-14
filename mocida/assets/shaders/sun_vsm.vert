#version 450
layout(location=0) in vec3 vWorld;
layout(set=1,binding=0) uniform Page {
    vec4 light;
    vec4 volume;
};
void main() {
    vec3 ls=vec3((vWorld.xz+vWorld.y*light.zw-light.xy)/volume.x+.5,(vWorld.y-volume.y)/volume.z);
    gl_Position=vec4(ls.x*2.-1.,1.-ls.y*2.,ls.z,1.);
}
