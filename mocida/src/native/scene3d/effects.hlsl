// Dynamic lights use the same camera, texture and world coordinates as mesh.hlsl.
cbuffer View : register(b0) { float4 rows[4]; };
cbuffer Effects : register(b1) { float4 fx[30]; };
Texture2D<float4> atlas : register(t0);
SamplerState linearClamp : register(s0);
struct Varyings {
    float4 position : SV_Position;
    float3 shade : COLOR0;
    float2 uv : TEXCOORD0;
    float3 world : TEXCOORD1;
    float4 surface : TEXCOORD2;
    float4 detail : TEXCOORD3;
    float4 extra : TEXCOORD4;
};
Varyings vertMain(float3 xyz:POSITION, float3 rgb:COLOR0, float2 uv:TEXCOORD0, float4 surface:TEXCOORD1, float4 detail:TEXCOORD2, float4 extra:TEXCOORD3) {
    float4 p = float4(xyz,1);
    Varyings o;
    o.position = float4(dot(rows[0],p),-dot(rows[1],p),dot(rows[2],p),dot(rows[3],p));
    o.world=xyz;
    o.shade=rgb;
    o.uv=uv;
    o.surface=surface;
    o.detail=detail;
    o.extra=extra;
    return o;
}
float3 unit(float3 x) { return x*rsqrt(max(dot(x,x),1e-12)); }
StructuredBuffer<float4> tree : register(t2);
// Intersect a shadow ray against the depth-first BVH without a stack.
float visibility(float3 p, float3 L, float distanceLimit) {
    float3 inv=1/(L+float3(abs(L.x)<1e-8,abs(L.y)<1e-8,abs(L.z)<1e-8)*1e-7);
    float strength=1;
    uint i=0;
    [loop] while(i<(uint)fx[29].x) {
        float4 a=tree[i], b=tree[i+1];
        if(a.w>0) {
            float3 first=(a.xyz-p)*inv, last=(b.xyz-p)*inv;
            float3 lo=min(first,last), hi=max(first,last);
            float entry=max(max(lo.x,lo.y),max(lo.z,0));
            float exitT=min(min(hi.x,hi.y),min(hi.z,distanceLimit));
            i=entry>exitT ? (uint)a.w : i+3;
            continue;
        }
        float3 edge=tree[i+2].xyz;
        i+=3;
        float3 h=cross(L,edge);
        float det=dot(b.xyz,h);
        if(abs(det)<1e-7) continue;
        float3 diff=p-a.xyz;
        float u=dot(diff,h)/det;
        if(u<0 || u>1) continue;
        float3 q=cross(diff,b.xyz);
        float v=dot(L,q)/det;
        float t=dot(edge,q)/det;
        if(v>=0 && u+v<=1 && t>.002 && t<distanceLimit) {
            strength*=1+a.w;
            if(strength<.01) return 0;
        }
    }
    return strength;
}
// A directional depth map shares the shadow buffer with the optional BVH.
// A slope-scaled receiver bias and tent PCF reduce acne and staircase edges.
float shadowMapPCF(float3 p, float ndl) {
    float4 q = float4(p,1);
    float3 uvz = float3(dot(q,tree[0]),dot(q,tree[1]),dot(q,tree[2]));
    if(any(uvz<0) || any(uvz>1)) return 1;
    int size=(int)(-fx[29].x);
    float4 params=tree[3];
    int radius=clamp((int)params.y,0,3);
    float bias=params.x*(1+2*(1-abs(ndl)));
    int2 coord=int2(uvz.xy*size);
    float lit=0,total=0;
    [loop] for(int y=-radius;y<=radius;y++) {
        [loop] for(int x=-radius;x<=radius;x++) {
            int2 loc=clamp(coord+int2(x,y),0,size-1);
            int offset=loc.x+loc.y*size;
            float d=tree[4+(offset>>2)][offset&3];
            float weight=(radius+1-abs(x))*(radius+1-abs(y));
            lit+=step(uvz.z-bias,d)*weight;
            total+=weight;
        }
    }
    return lerp(1,lit/max(total,1),params.z);
}
float4 fragMain(Varyings input):SV_Target {
    float4 t=atlas.Sample(linearClamp,input.uv);
    float alpha=t.a*input.surface.x;
    float3 n=unit(cross(ddx(input.world),ddy(input.world)));
    float3 v=unit(fx[0].xyz-input.world);
    if(dot(n,v)<0) n=-n;
    float3 mr=1, emissive=0;
    float ao=1;
    float3 px=ddx(input.world),py=ddy(input.world);
    float2 u=ddx(input.detail.xy),w=ddy(input.detail.xy);
    float det=u.x*w.y-u.y*w.x;
    if(input.detail.x>0 && abs(det)>1e-14) {
        float3 normal=atlas.SampleLevel(linearClamp,input.detail.xy,0).xyz*2-1;
        float3 tangent=unit((px*w.y-py*u.y)*sign(det));
        float3 bitangent=unit((py*u.x-px*w.x)*sign(det));
        n=unit(tangent*normal.x+bitangent*normal.y+n*normal.z);
    }
    if(input.detail.z>0) mr=atlas.SampleLevel(linearClamp,input.detail.zw,0).rgb;
    if(input.extra.x>0) ao=atlas.SampleLevel(linearClamp,input.extra.xy,0).r;
    if(input.extra.z>0) emissive=atlas.SampleLevel(linearClamp,input.extra.zw,0).rgb;
    if (input.surface.y>0) {
        clip(alpha-input.surface.y);
        alpha=1;
    }
    float3 base=t.rgb*input.shade;
    if (fx[29].w==1) return float4(.5*n+.5,alpha);
    if (fx[29].w==2) return float4((input.surface.z*mr.g).xxx,alpha);
    if (fx[29].w==3) return float4((input.surface.w*mr.b).xxx,alpha);
    if (fx[29].w==4) return float4(base,alpha);
    float3 color=base;
    if (fx[0].w>0) {
        float r=input.surface.z*mr.g, m=input.surface.w*mr.b;
        color=base*(fx[29].z>=1 ? fx[29].z-1 : .18);
        [loop] for (int i=0;i<(int)fx[0].w;++i) {
            float4 pos=fx[4+3*i], lamp=fx[5+3*i], cone=fx[6+3*i];
            float3 ray=unit(cone.xyz);
            float3 d=pos.xyz-input.world;
            float3 L=pos.w>0 ? unit(d) : -ray;
            float a=pos.w>0 ? saturate(1-length(d)/pos.w) : 1;
            a=a*a;
            if(cone.w>0) a*=smoothstep(cos(radians(cone.w)),cos(radians(.77*cone.w)),dot(-L,ray));
            if(a>0 && i==0 && fx[29].x<0)
                a*=shadowMapPCF(input.world,dot(n,L));
            else if(a>0 && (((uint)fx[29].y & (1u<<i))!=0u))
                a*=visibility(input.world+n*.006,L,pos.w>0?length(d):1e8);
            float spec=pow(saturate(dot(n,unit(v+L))),lerp(120,4,r));
            float3 fresnel=lerp(float3(.06,.06,.06),base,m);
            color+=lamp.rgb*lamp.a*a*saturate(dot(n,L))*(base*(1-.8*m)+spec*fresnel*(3-2*r));
        }
    }
    return float4(saturate(color*ao+emissive),alpha);
}
#ifdef POST
#if MSAA
Texture2DMS<float> zbuffer:register(t1);
float readZ(int2 p) { return zbuffer.Load(p,0); }
#else
Texture2D<float> zbuffer:register(t1);
float readZ(int2 p) { return zbuffer.Load(int3(p,0)); }
#endif
struct Screen { float4 pos:SV_Position; float2 uv:TEXCOORD0; };
Screen full(uint id:SV_VertexID) {
    Screen s;
    s.uv=float2((id<<1)&2,id&2);
    s.pos=float4(s.uv*float2(2,-2)+float2(-1,1),0,1);
    return s;
}
float depthAt(float2 uv, float2 size) {
    float z=readZ(int2(clamp(uv*size,0,size-1)));
    float nearZ=fx[28].x,farZ=fx[28].y;
    return fx[28].z>0 ? nearZ/max(1-z*(1-nearZ/farZ),1e-7) : max(.001,(z-.5)*2*farZ);
}
float3 sampleAt(float2 uv){ return atlas.SampleLevel(linearClamp,uv,0).rgb; }
float4 finish(Screen s):SV_Target {
    uint w,h;atlas.GetDimensions(w,h);
    float2 size=float2(w,h), px=1/size, uv=s.uv, delta=uv-.5;
    float4 a=fx[1], b=fx[2], c=fx[3];
    float3 rgb=sampleAt(uv);
    float z=depthAt(uv,size);
    float blur=c.w*saturate(abs(z-c.z)/max(z,1));
    float3 bloom=0, sum=rgb;
    float ao=0, weight=1;
    [loop] for(int j=0;j<16;++j) {
        float angle=j*2.399963;
        float2 dir=float2(cos(angle),sin(angle))*sqrt((j+.5)/16.)*px;
        if (a.x>0) bloom+=max(sampleAt(uv+dir*12)-a.y,0);
        if (c.x>0) {
            float dz=(z-depthAt(uv+dir*9,size))/max(z,1);
            ao+=smoothstep(.002,.035,dz)*(1-smoothstep(.08,.36,dz));
        }
        if (blur>.2) {
            float2 q=uv+dir*blur;
            float wt=step(z*.96,depthAt(q,size));
            sum+=sampleAt(q)*wt;
            weight+=wt;
        }
    }
    rgb=sum/weight;
    if (c.y>0 && z<fx[28].y*.95) {
        float2 slope=float2(depthAt(uv+float2(px.x,0),size)-z,depthAt(uv+float2(0,px.y),size)-z)/max(z,1);
        float3 n=unit(float3(slope*size,-1));
        float3 ray=reflect(unit(float3(delta,1)),n);
        [loop] for(int k=1;k<=24;++k) {
            float t=k*.028;
            float2 q=uv+ray.xy*t;
            if(any(q<0)||any(q>1))break;
            float gap=z*(1+ray.z*t)-depthAt(q,size);
            if(gap>0 && gap<.045*z) {
                rgb=lerp(rgb,sampleAt(q),c.y*(1-abs(n.z))*(1-t));
                break;
            }
        }
    }
    if(b.w>0) {
        float2 shift=delta*px*b.w;
        rgb.rb+=float2(sampleAt(uv+shift).r,sampleAt(uv-shift).b)-sampleAt(uv).rb;
    }
    rgb=max(0,(rgb*saturate(1-c.x*ao/16)+a.x*bloom/16)*a.z);
    rgb=lerp(rgb,saturate((rgb*(2.51*rgb+.03))/(rgb*(2.43*rgb+.59)+.14)),a.w);
    rgb=lerp(dot(rgb,float3(.2126,.7152,.0722)).xxx,rgb,b.y);
    rgb=((rgb-.5)*b.z+.5)*(1-b.x*smoothstep(.04,.5,dot(delta,delta)));
    return float4(saturate(rgb),1);
}
#endif
