// Address layout shared with mocida_vsm.h. The top-left 3x3 tiles are a
// contiguous fallback. Each detailed tile includes eight guard texels.
float vsmFilter(sampler2D atlas, vec2 pixel, float depth, float scale) {
    ivec2 at=ivec2(floor(pixel));
    vec2 f=fract(pixel);
    float gap=0.;
    for(int j=0;j<=1;j++)for(int i=0;i<=1;i++){
        vec2 w=1.-abs(vec2(i,j)-f);
        gap+=w.x*w.y*clamp(depth-texelFetch(atlas,at+ivec2(i,j),0).r,0.,.135);
    }
    float spread=smoothstep(.006,.105,gap);
    float blur=1.+spread*1.65;
    float shadow=0., total=0.;
    for(int j=-1;j<=2;j++)for(int i=-1;i<=2;i++){
        vec2 offset=vec2(i,j)-f;
        vec2 w=max(vec2(0.),2.-abs(offset));
        ivec2 tap=at+ivec2(round(offset*blur+f));
        float delta=depth-texelFetch(atlas,tap,0).r;
        float bias=max(.00049,.00135*scale)+.00039*scale*blur*dot(abs(offset),vec2(1.));
        shadow+=w.x*w.y*smoothstep(bias,bias+max(.0008,.0026*scale),delta);
        total+=w.x*w.y;
    }
    return mix(.49,.35,spread)*shadow/max(total,.01);
}

float vsmVisibility(sampler2D atlas,vec3 p,vec4 light,vec4 volume,uvec4 table[20]){
    vec3 q=vec3((p.xz+p.y*light.zw-light.xy)/volume.x+.5,(p.y-volume.y)/volume.z);
    vec2 edge=min(q.xy,1.-q.xy);
    float weight=smoothstep(.01,.14,min(edge.x,edge.y));
    weight*=smoothstep(.002,.128,q.z)*(1.-smoothstep(.865,.994,q.z));
    if(weight<.001)return 1.;
    float tile=volume.w, remaining=1., shadow=0.;
    for(int n=16;n>=8;n/=2){
        vec2 uv=q.xy*float(n);
        int id=(n==16?64:0)+int(uv.x)+n*int(uv.y);
        uint word=table[id>>4][(id>>2)&3];
        int s=int((word>>uint(8*(id&3)))&255u)-1;
        if(s<0)continue;
        vec2 origin=s<6?vec2(3+s%2,s/2):vec2((s-6)%5,3+(s-6)/5);
        vec2 local=fract(uv);
        vec2 pixel=origin*tile+7.5+local*(tile-16.);
        // Crossfade into the next available level at page boundaries.
        vec2 margin=min(local,1.-local);
        float blend=smoothstep(0.,.035,min(margin.x,margin.y));
        shadow+=remaining*blend*vsmFilter(atlas,pixel,q.z,1536./((tile-16.)*float(n)));
        remaining*=1.-blend;
        if(remaining<.001)return 1.-weight*shadow;
    }
    shadow+=remaining*vsmFilter(atlas,q.xy*(tile*3.)-.5,q.z,512./tile);
    return 1.-weight*shadow;
}
