// Sample integrated optical depth between the two enclosing layers.
layout(set=2,binding=1) uniform sampler2D fogVolume;
float fogAtDepth(vec2 ndc, float distanceToSurface) {
    float layer = clamp((distanceToSurface-125.)*.003,0.,9.);
    float strip = min(2., floor(layer/3.));
    vec2 halfTexel = .5/vec2(256,144);
    vec2 uv = clamp(ndc*vec2(.5,-.5)+.5,halfTexel,1.-halfTexel);
    vec4 od = textureLod(fogVolume,vec2((uv.x+strip)/3.,uv.y),0.);
    float offset = layer-strip*3.;
    int index = min(2,int(offset));
    return 1.-exp(-mix(od[index],od[index+1],offset-float(index)));
}
