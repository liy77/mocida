#version 450
// RGBA16F stores four successive boundaries. Neighbouring strips share
// their end samples, so one bilinear tap suffices at any surface depth.
layout(set=3,binding=0,std140) uniform FogView {
    vec4 eyeTime;
    vec4 rotation;
    vec4 projection;
} camera;
layout(location=0) out vec4 depths;

float vnHash(vec2 p) {
    uvec2 cell = uvec2(ivec2(floor(p)));
    uint bits = (cell.x * 0x8da6b343u) ^ (cell.y * 0xd8163841u);
    bits ^= bits >> 13;
    bits *= 0x85ebca6bu;
    bits ^= bits >> 16;
    return float(bits & 0x00ffffffu) / 16777216.0;
}

float vnNoise(vec2 p) {
    vec2 cell = floor(p);
    vec2 w = fract(p);
    w = w * w * (3.0 - 2.0 * w);
    return mix(mix(vnHash(cell), vnHash(cell + vec2(1, 0)), w.x),
               mix(vnHash(cell + vec2(0, 1)), vnHash(cell + vec2(1, 1)), w.x), w.y);
}

void main() {
    vec2 size = camera.projection.zw;
    int first = int(gl_FragCoord.x / size.x)*3;
    vec2 uv = fract(gl_FragCoord.xy/size);
    vec2 screen = (uv*2.-1.)/camera.projection.xy;
    vec4 r = camera.rotation;
    float z = -screen.y*r.w-r.z;
    vec3 direction = normalize(vec3(screen.x*r.x-z*r.y,screen.y*r.z-r.w,screen.x*r.y+z*r.x));
    float time = camera.eyeTime.w;
    vec2 wind = vec2(-.084,.036)*time;
    float opticalDepth = 0.;
    const float lengthInAir = 3000./9.;
    depths = vec4(0.);
    for (int i=0; i<first+3; ++i) {
        vec3 p = camera.eyeTime.xyz + direction*(125.+lengthInAir*(float(i)+.5));
        float height = max(-p.y, 0.0);
        vec2 q = p.xz * .0025 + wind + vec2(.0008,-.0014)*height;
        float curl = vnNoise(q * 1.42 + vec2(.04*time, height*.004));
        vec2 flow = q + vec2(curl, -curl) * .78;
        float billow = vnNoise(flow + vec2(3.6, 7.8));
        float plume = vnNoise(flow * 2.75 - wind * .46 + vec2(.003*height, -.051*time));
        float tendril = vnNoise(flow * 6.4 + vec2(.011*height, .08*time));
        float bank = smoothstep(.32, .71, .52*billow + .32*plume + .16*tendril);
        float ceiling = 58.0 + 242.0*billow + 94.0*plume;
        float layer = 1.0 - smoothstep(ceiling*.25, ceiling*1.45, height);
        opticalDepth += lengthInAir * (.000035 + .00165 * bank * (.13 + .87*layer));
        if (i+1 >= first) depths[i+1-first] = opticalDepth;
    }
}
