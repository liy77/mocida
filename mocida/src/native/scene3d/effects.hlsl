// Dynamic lights use the same camera, texture and world coordinates as mesh.hlsl.
cbuffer View : register(b0) { float4 rows[4]; };
cbuffer Playback : register(b2) { uint mediaFrame; };
cbuffer Effects : register(b1) { float4 fx[30]; };
Texture2D<float4> atlas : register(t0);
SamplerState linearClamp : register(s0);
struct Varyings {
    float4 position : SV_Position;
    float3 shade : COLOR0;
    centroid float2 uv : TEXCOORD0;
    float3 world : TEXCOORD1;
    nointerpolation float4 surface : TEXCOORD2;
    centroid float4 detail : TEXCOORD3;
    centroid float4 extra : TEXCOORD4;
    nointerpolation uint materialMode : TEXCOORD5;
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
    // Classify before perspective interpolation. A constant 1 may interpolate
    // to 0.99999994 on a sub-pixel triangle, misreading normals as emission.
    o.materialMode=extra.w==1 ? (surface.y==1 ? 2u : 1u) : 0u;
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
float mapDepth(int2 pixel,int size){
    int2 loc=clamp(pixel,0,size-1);
    int offset=loc.x+loc.y*size;
    return tree[4+(offset>>2)][offset&3];
}
// Follow the receiver plane and use the four nearest depths to estimate
// blocker separation. World-space units and filter match soft_shadow.glsl.
float filteredOcclusion(float3 q,float3 normal,int size){
    float3 plane=float3(dot(normal,tree[0].xyz),dot(normal,tree[1].xyz),dot(normal,tree[2].xyz));
    float2 dz=clamp(-plane.xy/(abs(plane.z)>1.e-10?plane.z:1.e-10),-8,8)/size;
    float scale=1536./size, slope=length(dz);
    float bias=max(.00020,.00046*scale)+min(.0012,.12*slope);
    float softness=max(.00046,.00103*scale);
    float2 pixel=q.xy*size-.5;
    float gap=0;
    [unroll] for(int j=0;j<2;j++) [unroll] for(int i=0;i<2;i++){
        int2 at=int2(floor(pixel))+int2(i,j);
        float2 d=at-pixel, w=1-abs(d);
        gap+=w.x*w.y*clamp(q.z+dot(d,dz)-mapDepth(at,size)-bias,0,.15);
    }
    float spread=smoothstep(.003,.091,gap);
    float radius=lerp(1.65,2.50,spread);
    float occluded=0,total=0;
    [loop] for(int y=-2;y<=2;y++) [loop] for(int x=-2;x<=2;x++){
        int2 at=int2(floor(pixel+.5))+int2(x,y);
        float2 d=at-pixel, w=max(0,1-d*d/(radius*radius));
        float delta=q.z+dot(d,dz)-mapDepth(at,size);
        float weight=w.x*w.y;
        occluded+=weight*smoothstep(bias,bias+softness,delta);
        total+=weight;
    }
    return (1-smoothstep(.016,.049,slope))*lerp(.62,.39,spread)*occluded/max(.01,total);
}
// A directional depth map shares the shadow buffer with the optional BVH.
// A slope-scaled receiver bias and tent PCF reduce acne and staircase edges.
float shadowMapPCF(float3 p, float ndl, float3 normal) {
    float4 q = float4(p,1);
    float3 uvz = float3(dot(q,tree[0]),dot(q,tree[1]),dot(q,tree[2]));
    if(any(uvz<0) || any(uvz>1)) return 1;
    int size=(int)(-fx[29].x);
    float4 params=tree[3];
    if(fx[29].w<0)return 1-filteredOcclusion(uvz,normal,size)*params.z;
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
// The native perspective view is orthogonal, with the eye encoded in
// each plane offset. A resident mesh can be replayed with a new view.
float3 cameraEye() {
    if (dot(rows[3].xyz,rows[3].xyz)<.5) return fx[0].xyz;
    return -rows[0].xyz*rows[0].w/dot(rows[0].xyz,rows[0].xyz)
           -rows[1].xyz*rows[1].w/dot(rows[1].xyz,rows[1].xyz)
           -rows[3].xyz*rows[3].w;
}
float wetNoise(float2 p) {
    float2 cell=floor(p), f=frac(p);
    f=f*f*(3-2*f);
    float4 k=dot(cell,float2(1,57))+float4(0,1,57,58);
    float4 h=frac(sin(k)*43758.5453);
    return lerp(lerp(h.x,h.y,f.x),lerp(h.z,h.w,f.x),f.y);
}
// Nearest world hit, including geometry behind the camera. Coordinates are
// in the original Y-down Scene3D frame. The last float selects an ellipsoid.
float3 reflectCity(float3 origin, float3 dir) {
    uint side=(uint)(-fx[29].x);
    uint first=4+side*side/4;
    uint count=(uint)tree[3].w;
    float3 inv=1/(dir+float3(abs(dir.x)<1e-6,abs(dir.y)<1e-6,abs(dir.z)<1e-6)*1e-5);
    float best=5100, tag=-1;
    [loop] for(uint j=0;j<count;j++){
        float4 a=tree[first+2*j], b=tree[first+2*j+1];
        float3 t0=(a.xyz-origin)*inv, t1=(b.xyz-origin)*inv;
        float3 lo=min(t0,t1), hi=max(t0,t1);
        float t=max(lo.x,max(lo.y,lo.z));
        if(t>=best || min(hi.x,min(hi.y,hi.z))<max(.5,t)) continue;
        if(b.w>.5){
            float3 scale=2/max(b.xyz-a.xyz,.01);
            float3 p=(origin-(a.xyz+b.xyz)*.5)*scale, v=dir*scale;
            float A=dot(v,v), B=dot(p,v), disc=B*B-A*(dot(p,p)-1);
            if(disc<=0) continue;
            t=(-B-sqrt(disc))/A;
        }
        if(t>.5 && t<best){ best=t; tag=a.w; }
    }
    float3 sky=lerp(float3(.46,.54,.59),float3(.21,.32,.46),saturate(-dir.y));
    if(tag<0) return sky;
    float3 tint=tag==1?float3(.41,.26,.19):tag==2?float3(.53,.49,.39):
                tag==3?float3(.28,.39,.32):tag==4?float3(.16,.14,.12):float3(.14,.22,.16);
    return lerp(tint,sky,1-exp(-best*.00034));
}
// Diffuse contact and local fixture shadows. All distances are in world cm.
// A single directional depth map cannot represent the short range of room
// lights or the loss of bounce light between a bookcase and a wall.
float roomSegment(float2 p, float2 a, float2 b) {
    float2 v=b-a;
    return length(p-a-v*clamp(dot(p-a,v)/max(dot(v,v),.01),0.,1.));
}
float roomBox(float2 p,float2 halfSize) {
    float2 d=abs(p)-halfSize;
    return length(max(d,0.))+min(max(d.x,d.y),0.);
}
float roomFalloff(float distance,float radius) {
    float x=max(0.,distance)/radius;
    return exp2(-x*x);
}

float pedestalContact(float2 p) {
    // The carved feet are in two opposing pairs, rotated 37 degrees.
    float2 u=abs(float2(dot(p,float2(.80,-.60)),dot(p,float2(.60,.80))));
    float d=length(float2(max(0.,max(u.x,u.y)-53.),min(u.x,u.y)));
    float feet=roomFalloff(d,5.8)*smoothstep(16.,50.,length(u));
    float under=roomFalloff(length(p),53.);
    return .23*under+.48*feet;
}

float seatContact(float2 p,float2 cs) {
    float2 q=float2(dot(p,float2(cs.x,-cs.y)),dot(p,cs.yx));
    // Back legs splay towards the floor. A broad penumbra lies under the seat.
    float2 foot=float2(abs(q.x)-18.,abs(q.y-2.)-21.);
    return .54*roomFalloff(length(foot),4.7)+.21*roomFalloff(roomBox(q,float2(14.,15.)),13.);
}

// Look up the solid angle lost at the ends and top of a run of shelving.
// This softens the upper silhouette without drawing a dark strip through gaps.
float shelfContact(float3 p,float2 halfSize,float height) {
    float d=roomBox(p.xz,halfSize);
    float above=max(0.,-height-p.y);
    float edge=length(float2(max(d,0.),above));
    float base=roomFalloff(max(0.,d),16.)*roomFalloff(abs(p.y),27.);
    float wall=roomFalloff(edge,25.)*smoothstep(1.,10.,d);
    float cap=roomFalloff(above,37.)*roomFalloff(max(0.,d),12.)*smoothstep(.5,7.,above);
    return max(.46*base,max(.28*wall,.32*cap));
}

float libraryOcclusion(float3 p) {
    float ao=0.;
    if (p.z<4100.) {
        float3 side=float3(abs(p.x-6810.)-505.,p.y,p.z-3755.);
        ao=shelfContact(side,float2(25.,330.),262.);
        // Vault and side wall meet behind the shelving.
        float wall=max(0.,528.-abs(p.x-6810.));
        float corner=length(float2(wall,max(0.,p.y+344.)));
        ao=max(ao,.27*roomFalloff(corner,42.));
        // The dark oak crossbeams sit 24 cm below the ceiling. Each is
        // supported by a wider corbel on both walls of the annex.
        if(p.y < -253.) {
            float beamZ=min(abs(p.z-3513.5),min(abs(p.z-3703.5),abs(p.z-3923.5)));
            float joint=roomBox(float2(beamZ,p.y+295.5),float2(19.,13.5));
            float seat=roomFalloff(joint,14.)*roomFalloff(wall,17.);
            float beam=roomFalloff(max(0.,beamZ-9.5),20.)*roomFalloff(p.y+344.,21.);
            float end=roomFalloff(wall,24.)*roomFalloff(beamZ,21.)*roomFalloff(abs(p.y+312.),20.);
            ao=max(ao,max(.41*seat,.25*beam+.22*end));
        }
        if(abs(p.y)<4. && abs(p.x-7100.)<250. && p.z>3700.) {
            float2 t=p.xz-float2(7100.,3948.);
            float2 c=p.xz-float2(7050.,3842.);
            float contact=max(pedestalContact(t),seatContact(c,float2(.906308,.422618)));
            // Project the top, seat and back away from the pendant at (6810,-272,3703).
            // The farther a surface is above the floor, the wider its penumbra.
            float2 top=float2(290.,245.)*(83./189.);
            float projectedShade=1.-smoothstep(66.,114.,length(t-top));
            projectedShade=max(projectedShade,.74*(1.-smoothstep(17.,43.,roomSegment(t,float2(0.,0.),top))));
            float2 seat=float2(240.,139.)*(47./225.);
            projectedShade=max(projectedShade,.86*(1.-smoothstep(14.,38.,length(c-seat))));
            float2 back=float2(232.,121.)*(92./180.)-float2(8.,18.);
            projectedShade=max(projectedShade,.54*(1.-smoothstep(10.,31.,roomSegment(c,seat,back))));
            ao=max(ao,(contact+(1.-contact)*projectedShade*.31)*(1.-smoothstep(1.,4.,abs(p.y))));
        }
    } else {
        ao=shelfContact(p-float3(7313.,0.,5340.),float2(28.,378.),294.);
        float x=clamp(round((p.x-6855.)/275.),-1.,1.)*275.+6855.;
        ao=max(ao,shelfContact(p-float3(x,0.,5860.),float2(122.,28.),294.));
    }
    return ao;
}

float interiorOcclusion(float3 p, float sceneTag) {
    if(p.x>6200. && p.x<7420. && p.z>3350. && p.z<5920. && p.y>=-357. && p.y<5.)
        return libraryOcclusion(p);
    bool upstairs=abs(p.y+360.)<4.;
    float plane=1.-smoothstep(1.,4.,abs(p.y+(upstairs?360.:0.)));
    if(plane<=0.)return 0.;
    float ao=0.;
    if(upstairs) {
        ao=max(pedestalContact((p.xz-float2(4242.,5047.))/.90),
               seatContact((p.xz-float2(4242.,5140.))/1.04,float2(-1.,0.)));
    } else if(p.x>4000. && p.x<5000. && p.z>4000.) {
        ao=max(pedestalContact((p.xz-float2(4336.,5101.))/.90),
               seatContact(p.xz-float2(4220.,4018.),float2(-.98163,.19081)));
    } else if(p.x>2700. && p.x<3300. && p.z< -6000.) {
        bool west=p.x<3000.;
        float2 t=west?float2(2870.,-6200.):float2(3130.,-6500.);
        float2 c=west?float2(2860.,-6310.):float2(3140.,-6390.);
        ao=max(pedestalContact(p.xz-t),seatContact((p.xz-c)/1.04,float2(.99619,.08716)*(west?1.:-1.)));
    } else if(p.x>11000. && p.x<17000.) {
        // The two wings are mirrored around the elevator.
        float2 q=float2(abs(p.x-14000.)-396.,abs(p.z-(p.z>6000.?8000.:4000.))-320.);
        ao=pedestalContact(q);
    } else if(abs(sceneTag-204776.75)<.05) {
        // The prologue shares coordinates with the Mendes house.
        ao=.38*roomFalloff(roomBox(p.xz-float2(-1956.,4570.),float2(66.,47.)),27.);
        ao=max(ao,.41*roomFalloff(roomBox(p.xz-float2(-2624.,5412.),float2(107.,57.)),18.));
        ao=max(ao,.42*roomFalloff(roomBox(p.xz-float2(-2405.,5186.),float2(31.,18.)),13.));
        ao=max(ao,.30*roomFalloff(roomBox(p.xz-float2(-2491.,4420.),float2(95.,24.)),16.));
    } else if(p.x< -2000.) {
        ao=seatContact(p.xz-float2(-2130.,4970.),float2(.84805,-.52992));
        ao=max(ao,.36*roomFalloff(roomBox(p.xz-float2(-2186.,5060.),float2(69.,34.)),14.));
        ao=max(ao,pedestalContact((p.xz-float2(-10878.,1790.))/.91));
        ao=max(ao,pedestalContact((p.xz-float2(-14335.,2034.))/.92));
    } else if(sceneTag>=204777.5 && sceneTag<=204779.5) {
        float2 desk=p.z< -1000.?float2(800.,-1950.):float2(500.,-195.);
        float2 chair=p.z< -1000.?float2(705.,-1955.):float2(595.,-190.);
        ao=max(.38*roomFalloff(roomBox(p.xz-desk,float2(40.,78.)),14.),
               .35*roomFalloff(length(p.xz-chair),27.));
    }
    return ao*plane;
}
float fixtureWash(float3 p, float3 normal, float3 fixture, float reach) {
    float3 offset = fixture - p;
    float d = max(length(offset), 1.0);
    float falloff = 1.0 / (1.0 + (d * d) / (reach * reach * 0.19));
    float facing = max(0.0, dot(normal, offset / d));
    return falloff * (1.0 - smoothstep(reach * 0.65, reach, d)) * (0.21 + 0.79 * facing);
}

float windowWash(float3 p, float3 normal, float3 windowCenter, float reach) {
    float3 offset = windowCenter - p;
    float d = max(length(offset), 1.0);
    return (1.0 - smoothstep(0.0, reach, d)) * (0.17 + 0.83 * max(0.0, dot(normal, offset / d)));
}

float3 gradeScene(float3 color, float weight) {
    color = max(color, (0.0).xxx);


    float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
    // A soft contrast curve with a cool shadow tint and warm highlight roll-off.
    float shadows = 1.0 - smoothstep(0.06, 0.55, luma);
    float highlights = smoothstep(0.35, 1.0, luma);
    float contrast = .90 + .17 * smoothstep(.06, .65, luma);
    float3 graded = lerp((luma).xxx, color, lerp(.88,1.02,highlights)) * contrast;
    graded += shadows * smoothstep(0.0,.12,luma) * float3(-.018,.004,.025);
    graded += highlights * float3(.034,.011,-.024);
    float highlight=max(graded.r,max(graded.g,graded.b));
    graded/=1.+.36*max(highlight-.82,0.);
    float neutral = dot(graded,float3(.2126,.7152,.0722));
    float signalColor = smoothstep(.08,.40,graded.r-max(graded.g,graded.b));
    float saturation = lerp(.48,.85,signalColor);
    graded = max((0.0).xxx,lerp((neutral).xxx,graded,saturation));
    float tint = smoothstep(.018,.18,neutral)*(1.0-smoothstep(.58,.94,neutral))*(1.0-.6*signalColor);
    graded = graded*lerp((1.0).xxx,float3(.91,1.035,.94),tint * .55);

    return lerp(color,graded,weight);
}

float3 metered(float3 color){
        float value = dot(color, float3(.2126, .7152, .0722));
        float midtones = smoothstep(.018, .125, value) * (1. - smoothstep(.60, .99, value));
        // A single shoulder for all three channels retains hue around
        // warm bulbs and specular peaks. Keep the black samplePos anchored.
        color=max(color,(0.).xxx);
        float low=smoothstep(.024,.13,value)*(1.-smoothstep(.16,.4,value));
        color *= 1.-.115*midtones+.074*low;
        float peak=max(color.r,max(color.g,color.b));
        float over=max(peak-.715,0.);
        color*=(min(peak,.715)+.285*over/(.285+over))/max(peak,.00001);
        float luma=dot(max(color,(0.).xxx),float3(.2126,.7152,.0722));
        float mid=smoothstep(.037,.24,luma)*(1.-smoothstep(.46,.79,luma));
        float deep=smoothstep(.009,.072,luma)*(1.-smoothstep(.10,.24,luma));
        return lerp(luma.xxx,color,1.+mid*.068)*(1.+mid*.116+deep*.105);
}

// Nine depth slices through moving low fog. Positions are in centimetres,
 // positive Y points down. Interpolate optical depth before tonemapping.
float3 campaignFog(float3 rgb,float3 eye,float3 pos,float distanceToEye) {
    bool inside=fx[28].z==4;
    bool trip=fx[28].z==3;
    float3 dir=unit(pos-eye);
    float d=distanceToEye;
    if(trip) return lerp(rgb,float3(.19,.27,.29),1-exp(-max(0,d-350)*.00029));
    float start=inside?230:132;
    float falloff=inside?1480:1220;
    float f=max(0,d-start)/falloff;
    float T=exp(-f*f*(inside?1.45:1.17));
    float3 mist=inside?float3(.054,.063,.064):float3(.29,.321,.348);
    if(!inside){
        float high=smoothstep(-.16,.54,dir.y);
        mist*=.87+.19*high;
        float span=clamp(d-125,0,3000);
        float depth=0;
        float2 wind=float2(-.044,.019)*(mediaFrame/24.);
        [branch] if(d>125 && T>.002) {
            [unroll] for(int i=0;i<9;++i) {
                float3 p=eye+dir*(125+span*(i+.5)/9);
                float height=max(0,-p.y);
                float2 q=p.xz*.0019+wind+height*float2(.0015,-.0027);
                float n=wetNoise(q),plume=wetNoise(q*2.2-wind*.7);
                float ceiling=82+285*n+116*plume;
                float layer=.31+.69*(1-smoothstep(ceiling*.25,ceiling*1.45,height));
                depth+=.00016+.0022*smoothstep(.32,.71,n*.76+plume*.24)*layer;
            }
            T*=1-(1-exp(-depth*span/9))*smoothstep(140,610,d)*.61;
        }
    }
    rgb=lerp(rgb,dot(rgb,float3(.2126,.7152,.0722)).xxx,(1-T)*.35);
    rgb*=lerp(1,inside?.81:.77,smoothstep(95,430,d));
    return lerp(mist,rgb,T);
}
float roomVisibility(float3 origin,float3 offset){
    float len=length(offset);
    float3 dir=unit(offset);
    if(fx[29].w>=0 || len<12) return visibility(origin,dir,len);
    float3 u=unit(cross(dir,abs(dir.y)>.95?float3(1,0,0):float3(0,1,0)));
    float3 w=cross(dir,u);
    // Symmetric area emitter. Four taps keep occlusion stable as the
    // camera moves, with tight contacts and a softer distant silhouette.
    float result=0;
    [loop] for(int j=0;j<4;j++){
        float3 delta=offset+(j<2?u:w)*((j&1)?6.:-6.);
        result+=visibility(origin,unit(delta),length(delta));
    }
    return result/4;
}
float4 fragMain(Varyings input):SV_Target {
    // Filmstrip material: atlas bounds in detail, local UV and page in extra.
    // Reject inactive pages before depth writes; the selected page is emissive.
    if(input.materialMode==2u) {
        uint tick=mediaFrame%384;
        if((uint)round(input.extra.z*255)!=tick/24) discard;
        float2 cell=float2(tick%4,(tick%24)/4);
        float2 inset=float2(.022,.034);
        float2 local=(cell+lerp(inset,1-inset,saturate(input.extra.xy)))/float2(4,6);
        float3 video=atlas.SampleLevel(linearClamp,lerp(input.detail.xy,input.detail.zw,local),0).rgb;
        float scan=.93+.045*sin(input.extra.y*245+tick*.25);
        return float4(saturate(video*float3(.91,1,1.06)*scan+float3(.025,.037,.05)),1);
    }
    float4 t=atlas.Sample(linearClamp,input.uv);
    // Filter minified charts without reading beyond the adjacent atlas tile.
    float2 du=ddx(input.uv), dv=ddy(input.uv);
    uint texW,texH;atlas.GetDimensions(texW,texH);
    float2 texSize=float2(texW,texH);
    float footprint=max(length(du*texSize),length(dv*texSize));
    if(fx[29].w<0 && footprint>1.1){
        float2 r=clamp((du+dv)*.27,-1.75/texSize,1.75/texSize);
        float2 s=clamp((du-dv)*.27,-1.75/texSize,1.75/texSize);
        float4 filtered=(atlas.SampleLevel(linearClamp,input.uv+r,0)+atlas.SampleLevel(linearClamp,input.uv-r,0)
                        +atlas.SampleLevel(linearClamp,input.uv+s,0)+atlas.SampleLevel(linearClamp,input.uv-s,0))*.25;
        t=lerp(t,filtered,.88*smoothstep(1.1,2.2,footprint));
    }
    float alpha=t.a*input.surface.x;
    float3 n=unit(cross(ddx(input.world),ddy(input.world)));
    float3 eye=cameraEye();
    float3 v=unit(eye-input.world);
    if(dot(n,v)<0) n=-n;
    float3 geomNormal=n;
    bool smoothMesh=input.materialMode==1u;
    if(smoothMesh) {
        float3 ns=unit(input.extra.xyz*2-1);
        if(dot(ns,ns)>.5)n=dot(ns,v)<0?-ns:ns;
    }
    float3 mr=1, emissive=0;
    float ao=1;
    float3 px=ddx(input.world),py=ddy(input.world);
    float2 u=ddx(input.detail.xy),w=ddy(input.detail.xy);
    float det=u.x*w.y-u.y*w.x;
    if(input.detail.x>0 && abs(det)>1e-14) {
        float3 normal=atlas.SampleLevel(linearClamp,input.detail.xy,0).xyz*2-1;
        float3 axis=(px*w.y-py*u.y)*sign(det);
        float3 tangent=unit(axis-n*dot(n,axis));
        float3 bitangent=cross(n,tangent);
        if(dot(bitangent,(py*u.x-px*w.x)*sign(det))<0) bitangent=-bitangent;
        n=unit(tangent*normal.x+bitangent*normal.y+n*normal.z);
    }
    if(input.detail.z>0) mr=atlas.SampleLevel(linearClamp,input.detail.zw,0).rgb;
    if(!smoothMesh && input.extra.x>0) ao=atlas.SampleLevel(linearClamp,input.extra.xy,0).r;
    if(!smoothMesh && input.extra.z>0) emissive=atlas.SampleLevel(linearClamp,input.extra.zw,0).rgb;
    if (input.surface.y>0) {
        float span=max(fwidth(alpha),.05);
        alpha=saturate((alpha-input.surface.y)/span+.5);
        clip(alpha-.01);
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
        float localOcclusion=0;
        float room=fx[28].z==4?1:0;
        bool storyRoom=room>0 && fx[29].w<0;
        bool hotel=storyRoom && eye.x>4070 && eye.x<4850 && eye.z>4150 && eye.z<5370;
        if(room>0) color+=base*float3(.034,.056,.082)*saturate(.5+.5*n.x);
        if(storyRoom && fx[29].w < -8) {
            // Cool indirect fill entering through the prologue windows.
            float3 win=float3(-2720,-148,clamp(input.world.z,4540,5300));
            color+=base*float3(.16,.21,.27)*windowWash(input.world,n,win,670.);
        }
        if(hotel) {
            base=t.rgb*lerp(input.shade,1,.20);
            color=base*float3(.51,.43,.35);
            bool upper=input.world.y < -360;
            float3 windowPos=upper?float3(4455,-516,5358):float3(4068,-145,4961);
            color+=base*fx[3].z*(upper?float3(.38,.51,.60):float3(.48,.58,.62))*windowWash(input.world,n,windowPos,upper?360:650);
        }
        [loop] for (int i=0;i<(int)fx[0].w;++i) {
            float4 pos=fx[4+3*i], lamp=fx[5+3*i], cone=fx[6+3*i];
            float3 ray=unit(cone.xyz);
            float3 d=pos.xyz-input.world;
            float3 L=pos.w>0 ? unit(d) : -ray;
            float a=pos.w>0 ? saturate(1-length(d)/pos.w) : 1;
            a=a*a;
            if(storyRoom && pos.w>0)a=fixtureWash(input.world,n,pos.xyz,pos.w);
            if(cone.w>0) a*=smoothstep(cos(radians(cone.w)),cos(radians(.77*cone.w)),dot(-L,ray));
            if(a>0 && i==0 && fx[29].x<0)
                a*=shadowMapPCF(input.world,dot(n,L),geomNormal);
            else if(a>.001 && dot(geomNormal,L)>0 && (((uint)fx[29].y & (1u<<i))!=0u)) {
                float3 origin=input.world+geomNormal*(room>0?.48:.006);
                float vis=pos.w>0?roomVisibility(origin,pos.xyz-origin):visibility(origin,L,1e8);
                localOcclusion=max(localOcclusion,(1-vis)*saturate(a*3.8)*saturate(dot(geomNormal,L)*1.35));
                a*=vis;
            }
            float spec=pow(saturate(dot(n,unit(v+L))),lerp(120,4,r));
            float3 fresnel=lerp(float3(.06,.06,.06),base,m);
            float diffuse=storyRoom?1:saturate(dot(n,L));
            color+=lamp.rgb*lamp.a*a*diffuse*(base*(1-.8*m)+spec*fresnel*(3-2*r));
        }
        color*=1-room*float3(.43,.40,.35)*localOcclusion*(storyRoom?.52:1);
    }
    if(fx[28].z==2 && fx[29].x<0 && geomNormal.y<-.72 && abs(input.world.y)<12) {
        float2 uv=input.world.xz*float2(.014,.009);
        float noise=.67*wetNoise(uv)+.24*wetNoise(uv*2.24)+.09*wetNoise(uv*6);
        float mask=smoothstep(.54,.67,noise)*saturate(1-length(input.world-eye)/2600);
        [branch] if(mask>.01 && tree[3].w>0) {
            float3 rd=reflect(-v,unit(lerp(float3(0,-1,0),n,.07)));
            float3 hit=reflectCity(input.world-float3(0,.8,0),rd);
            float grazing=1-saturate(v.y*-1);
            float amount=.55+.27*grazing+.16*pow(grazing,5);
            color=lerp(color,hit*min(1,.2+fx[5].w*.82),mask*amount);
        }
    }
    if(fx[29].w<0) {
        if(fx[28].z==4) color*=1-interiorOcclusion(input.world,fx[29].w < -8 ? 204776.75:204777.);
        color=gradeScene(color,fx[28].z==4 && eye.x>4070 && eye.x<4850?.36:1);
        if(fx[29].w < -8)color*=1.19;
    }
    if(fx[28].z>=2 && (fx[29].w>=0 || fx[28].z==3)) color=campaignFog(color,eye,input.world,length(input.world-eye));
    return float4(saturate(color*ao+emissive),alpha);
}
#ifdef POST
int qualityLevel(){return (int)abs(fx[29].w)&7;}
float3 localMist(float3 eye,float3 ray,float limit){
    float3 halo=0;
    [loop] for(int i=1;i<(int)fx[0].w;i++){
        float4 lamp=fx[5+i*3];float3 delta=fx[4+i*3].xyz-eye;
        float t=dot(delta,ray);float3 off=delta-ray*t;
        halo+=lamp.rgb*lamp.w*exp(-dot(off,off)*.000089)*.095*smoothstep(0.,135.,t)*(1.-smoothstep(810.,1750.,t))*smoothstep(-90.,46.,limit-t);
    }
    return halo;
}
float vnHash(float2 p) {
    uint2 cell = uint2(int2(floor(p)));
    uint bits = (cell.x * 0x8da6b343u) ^ (cell.y * 0xd8163841u);
    bits ^= bits >> 13;
    bits *= 0x85ebca6bu;
    bits ^= bits >> 16;
    return float(bits & 0x00ffffffu) / 16777216.0;
}

float vnNoise(float2 p) {
    float2 cell = floor(p);
    float2 w = frac(p);
    w = w * w * (3.0 - 2.0 * w);
    // Four corners use two distinct X values and two distinct Y values.
    // Keep the signed cell conversion and the order of interpolation.
    uint2 lo = uint2(int2(cell));
    uint2 hi = uint2(int2(cell + 1.0));
    uint2 x = uint2(lo.x, hi.x) * 0x8da6b343u;
    uint2 y = uint2(lo.y, hi.y) * 0xd8163841u;
    uint4 bits = x.xyxy ^ y.xxyy;
    bits ^= bits >> 13;
    bits *= 0x85ebca6bu;
    bits ^= bits >> 16;
    float4 h = float4(bits & 0x00ffffffu) / 16777216.0;
    return lerp(lerp(h.x,h.y,w.x), lerp(h.z,h.w,w.x), w.y);
}
float fogRoom(float2 samplePos, float2 low, float2 high) {
    float2 edge = min(samplePos - low, high - samplePos);
    return smoothstep(-100.0, 100.0, min(edge.x, edge.y));
}
float rainColumn(float2 p, float2 tile, float wind, float speed, float seed, float blood) {
    float u = (p.x - wind*p.y)/tile.x + seed;
    float phase = vnHash(float2(floor(u),seed));
    float v = (p.y - (mediaFrame/24.)*speed)/tile.y + phase;
    float2 cell = floor(float2(u,v));
    float id = vnHash(cell+float2(13.,-seed));
    if (id < .39) return 0.;
    float2 offset = frac(float2(u,v)) - float2(.09+.82*vnHash(cell+31.),
                                        .26+.48*frac(57.21*id));
    float span = lerp(.064,.162,frac(91.29*id))*(1.+.20*blood);
    float t = offset.y/span;
    float width = (.023+.014*frac(33.7*id)) * (1.+.19*blood);
    float radius = abs(offset.x)/width;
    float shaft = 1.-smoothstep(.0,1.,radius);
    float blur = smoothstep(-1.,-.04,t)*(1.-smoothstep(.02,.60,t));
    float glint = 1.-smoothstep(0.,.42,abs(t-.19));
    return shaft*(blur+.38*glint)*(.4+.6*frac(47.92*id));
}

float rainShell(float3 direction, float distanceCm, float radius, float2 tile, float speed, float seed, float blood){
    float d = radius/max(.48,length(direction.xz));
    float3 p = cameraEye() + direction*d;
    if (p.y>=1. || d>=distanceCm) return 0.;
    float blend = smoothstep(.54,.85,abs(direction.x)/max(.01,length(direction.xz)));
    float a=0., b=0.;
    if(blend<1.) a=rainColumn(p.xy,tile,.071,speed,seed,blood);
    if(blend>0.) b=rainColumn(p.zy,tile,-.042,speed,seed+9.,blood);
    return lerp(a,b,blend)*smoothstep(0.,radius*.22,distanceCm-d)*
           (1.-smoothstep(-12.,1.,p.y));
}

float3 cityRain(float3 color, float3 ray, float surfaceDistance, float cover) {
    if (cover >= .53 || surfaceDistance <= 176.) return color;
    float3 dir = -ray/surfaceDistance;
    float blood = 0.;
    float rain = .235*rainShell(dir,surfaceDistance,176.,float2(24.,99.),628.,17.,blood);
    rain += .173*rainShell(dir,surfaceDistance,370.,float2(28.,111.),543.,46.,blood);
    if(qualityLevel()>=3)
        rain += .119*rainShell(dir,surfaceDistance,632.,float2(35.,119.),482.,85.,blood);
    float exposure = (1.-smoothstep(.29,.53,cover))*(1.-smoothstep(.84,1.,abs(dir.y)));
    // Transmitted light stays local. A water streak can never darken the sky.
    float lum = dot(color,float3(.24,.67,.09));
    float3 light = lerp(float3(.39,.48,.54),float3(.19,.24,.27),smoothstep(.04,.49,lum));
    light += .48*max(color-(lum).xxx,(0.).xxx);
    float3 water = color + light;
    return lerp(color,lerp(water,water,blood),rain*exposure*(1.+.65*blood));
}
float driftingFog(float3 origin, float3 direction, float distanceToSurface) {
    // Fixed world-space slices prevent the density pattern sliding at depth edges.
    const float start = 125.0;
    float span = clamp(distanceToSurface - start, 0.0, 3000.0);
    if (span <= 0.0) return 0.0;
    int count = qualityLevel() <= 2 ? 5 : 9;
    float stepSize = 3000.0 / float(count);
    float time = (mediaFrame/24.);
    float2 wind = float2(-.084, .036) * time;
    float opticalDepth = 0.0;
    for (int i = 0; i < count; ++i) {
        float lengthInAir = clamp(span - float(i) * stepSize, 0.0, stepSize);
        if (lengthInAir <= 0.0) break;
        float3 p = origin + direction * (start + stepSize * (float(i) + .5));
        float height = max(-p.y, 0.0);
        float2 q = p.xz * .0025 + wind + float2(.0008,-.0014)*height;
        float curl = vnNoise(q * 1.42 + float2(.04*time, height*.004));
        float2 flow = q + float2(curl, -curl) * .78;
        float billow = vnNoise(flow + float2(3.6, 7.8));
        float plume = vnNoise(flow * 2.75 - wind * .46 + float2(.003*height, -.051*time));
        float tendril = vnNoise(flow * 6.4 + float2(.011*height, .08*time));
        float bank = smoothstep(.32, .71, .52*billow + .32*plume + .16*tendril);
        float ceiling = 82.0 + 285.0*billow + 116.0*plume;
        float layer = 1.0 - smoothstep(ceiling*.25, ceiling*1.45, height);
        opticalDepth += lengthInAir * (.00016 + .0022 * bank * (.31 + .69*layer));
    }
    return 1.0 - exp(-opticalDepth);
}

// Tiny airborne flecks are evaluated on depth slices, so nearby architecture
// hides particles behind it. Their slow drift gives the mist a particulate edge.
float floatingDust(float3 origin, float3 direction, float distanceToSurface) {
    float3 right = unit(rows[0].xyz);
    float result = 0.0;
    for (int i = 0; i < 3; ++i) {
        float d = 190.0 + 170.0 * float(i);
        if (distanceToSurface <= d + 20.0) continue;
        float3 p = origin + direction * d;
        float2 chart = float2(dot(p,right) + (mediaFrame/24.) * 3.0,
                          p.y + (mediaFrame/24.) * 1.3) / 42.0;
        float2 cell = floor(chart);
        float id = vnHash(cell + float2(float(i)*17.0, float(i)*31.0));
        if (id < .965) continue;
        float2 center = float2(vnHash(cell + 9.4), vnHash(cell + 27.8));
        float dotSize = length(frac(chart) - center);
        result += (1.0-smoothstep(.015,.055,dotSize)) * (1.0-float(i)*.23);
    }
    return clamp(result,0.0,1.0);
}
float serviceInterior(float2 eye) {
    float inside = fogRoom(eye, float2(3520., -2285.), float2(5310., -1670.));
    return inside * smoothstep(3520., 3970., eye.x);
}
float3 campaignVisibility(float3 color, float3 ray, bool sky) {
    float3 vWorld = cameraEye() - ray;
    // The side rooms are enclosed interiors outside the street grid.
    if (cameraEye().x < -10000.) return color;
    float2 eye = cameraEye().xz;
    float underground = max(serviceInterior(eye),
                            fogRoom(eye, float2(5265,-7220), float2(5875,-2820)));
    underground = max(underground, step(9300.,eye.x));
    float indoors = fogRoom(eye, float2(-3985,3900), float2(-1550,5860));
    indoors = max(indoors, fogRoom(eye, float2(4070,4150), float2(4850,5370)));
    indoors = max(indoors, fogRoom(eye, float2(4560,1865), float2(5320,2715)));
    indoors = max(indoors, fogRoom(eye, float2(5340,950), float2(6410,2710)));
    indoors = max(indoors, fogRoom(eye, float2(6258,3380), float2(7362,5892)));
    float alley = max(fogRoom(eye, float2(-4390,1510), float2(-4110,2520)),
                      fogRoom(eye, float2(4290,1690), float2(4535,2465)));
    alley = max(alley, fogRoom(eye, float2(3990,3580), float2(4950,4140)));
    indoors = max(indoors, alley);
    indoors = max(indoors, underground);
    float3 fogColor = lerp(float3(.112,.128,.136), float3(.054,.063,.064), indoors);
    fogColor = lerp(fogColor, float3(.074,.091,.098), underground);
    fogColor = lerp(fogColor, float3(.026,.033,.036), alley);
    float distance = length(ray);
    float daylight = saturate(fx[3].z);
    float openAir = 1.0 - indoors;
    float3 direction = -ray / max(distance,1.0);
    // Pale, low-contrast night air. The same radiance reaches the sky shell
    // and distant geometry. Only the density changes with viewing distance.
    float zenith = smoothstep(-.16,.54,-direction.y);
    // Keep the tall wheel visible from the midway. The camera blend spans
    // eight metres, so the denser fog outside the fair has no hard edge.
    float2 court=abs(eye-float2(2200.,-5400.));
    float fairAir=openAir*(1.-smoothstep(1920.,2720.,court.x))
                         *(1.-smoothstep(1230.,2030.,court.y));
    // Keep the milky, ground-hugging bank across the plaza, but let the
    // canopy and rooflines read against darker, colder air above it.
    float square = (1.-smoothstep(1200.,2420.,abs(eye.x)))
                 * (1.-smoothstep(2120.,3120.,abs(eye.y+180.)));
    float nightAir = square*openAir*(1.-daylight);
    float3 exteriorFog = lerp(float3(.29,.321,.348),float3(.674,.679,.668),daylight);
    exteriorFog *= (.87 + .19*zenith) * (1.-.22*fairAir*(1.-daylight));
    float3 blueHour = lerp(float3(.256,.334,.383),float3(.099,.163,.225),zenith);
    // The gap between the north arcades admits cool skylight through the
    // upper fog. A world-space lobe ends at approaching receivers, keeping
    // the fountain and nearby trees silhouetted from either side.
    if (nightAir > .001) {
        float3 gap = float3(0.,-546.,-1370.) - cameraEye();
        float hit = dot(gap,direction);
        float3 off = gap-direction*hit;
        off.x *= .84;
        float scatter = exp(-dot(off,off)*.0000048)
                      * smoothstep(60.,640.,hit)
                      * smoothstep(-120.,410.,distance-hit);
        blueHour += float3(.127,.151,.164)*scatter;
    }
    exteriorFog = lerp(exteriorFog,blueHour,nightAir);
    float3 halo = (0.).xxx;
    if (openAir > .01 && daylight < .99 && distance > 70.)
        halo = localMist(cameraEye(),direction,distance)*openAir*(1.-daylight)*.64;
    float bank = 0.;
    if (openAir > .01) {
        bank = driftingFog(cameraEye(),direction,sky ? 3400. : distance);
        // Far wisps follow world directions, never the screen or the UI.
        float2 plume = direction.xy*float2(4.,8.) + direction.z*float2(2.,1.8)
                   + cameraEye().xz*.001 + (mediaFrame/24.)*float2(.014,-.006);
        float mist = vnNoise(plume)*.64 + vnNoise(plume*2.8+bank)*.36;
        exteriorFog *= .91 + .19*bank + (mist-.5)*.21*smoothstep(185.,800.,distance);
    }
    fogColor = lerp(fogColor,exteriorFog,openAir);
    if (sky) return cityRain(fogColor+halo,ray,distance,indoors);
    float nearMask = smoothstep(95.0, 430.0, distance);
    float falloff = lerp(lerp(1220.0,1480.0,indoors),1080.0,underground);
    falloff += fairAir * (650. + 455.*zenith) + nightAir * (198. + 93.*zenith);
    falloff = lerp(falloff,365.,alley);
    falloff = lerp(falloff, 1570., step(9300.,eye.x));
    float hotelFrontage = fogRoom(eye, float2(2490, 4240), float2(4050, 5560))
                        * fogRoom(vWorld.xz, float2(3650, 4020), float2(4920, 5570));
    falloff = lerp(falloff,1380.,hotelFrontage);
    // Retain low mist between the player and the curb. The optical path
    // to the crown of a tree spends less time in that layer. Keep the
    // fair, service passages and enclosed rooms on their own fog curves.
    float clearAir = openAir*(1.-fairAir)*(1.-hotelFrontage)*(1.-step(9300.,eye.x));
    float aboveBank = smoothstep(97.,455.,-vWorld.y);
    float farLight = clearAir*smoothstep(350.,1250.,distance);
    falloff *= 1.+farLight*(.24+.18*aboveBank);
    float depth = max(0.,distance - lerp(132.,230.,indoors))/falloff;
    float transmission = exp(-depth * depth * lerp(1.45,1.17,openAir));
    transmission *= 1.-bank * openAir * smoothstep(140.,610.,distance)*(.61-.12*nightAir-.135*farLight);
    color=lerp(color,dot(color,float3(.26,.65,.09)).xxx,openAir*(.058+(.34-.145*farLight)*smoothstep(146.,1020.,distance))*(1.-.42*fairAir-.43*nightAir));
    float ambient = lerp(lerp(.77 + .06*daylight, .81, indoors), .87, underground) + .042*nightAir;
    ambient = lerp(ambient, .91, hotelFrontage);
    float3 fogged = lerp(fogColor,color*lerp(1.,ambient,nearMask),transmission);
    if (openAir > .01) {
        fogged += halo;
        fogged += float3(.11,.11,.11) * floatingDust(cameraEye(), direction, distance) * openAir;
    }
    return cityRain(fogged, ray, distance, indoors);
}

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
// Directional luma filter after resolving MSAA, before the HUD is drawn.
float luminance(float3 c){return dot(c,float3(.299,.587,.114));}
float3 smoothEdge(float2 uv,float2 px,float3 mid){
    float a=luminance(sampleAt(uv+px*float2(-1,-1)));
    float b=luminance(sampleAt(uv+px*float2(1,-1)));
    float c=luminance(sampleAt(uv+px*float2(-1,1)));
    float d=luminance(sampleAt(uv+px));
    float t=luminance(mid);
    float lo=min(t,min(min(a,b),min(c,d))),hi=max(t,max(max(a,b),max(c,d)));
    if(hi-lo<max(.022,hi*.125))return mid;
    float2 dir=float2(c+d-a-b,a+c-b-d);
    float reduce=max((a+b+c+d)*.03125,.005);
    dir=clamp(dir/(min(abs(dir.x),abs(dir.y))+reduce),-5,5)*px;
    float3 narrow=.5*(sampleAt(uv-dir/6)+sampleAt(uv+dir/6));
    float3 wide=.5*narrow+.25*(sampleAt(uv-dir*.5)+sampleAt(uv+dir*.5));
    float y=luminance(wide);
    return lerp(mid,y<lo||y>hi?narrow:wide,.72);
}
float4 finish(Screen s):SV_Target {
    uint w,h;atlas.GetDimensions(w,h);
    float2 size=float2(w,h), px=1/size, uv=s.uv, delta=uv-.5;
    float4 a=fx[1], b=fx[2], c=fx[3];
    float3 rgb=sampleAt(uv);
    if(fx[28].z>=2)rgb=smoothEdge(uv,px,rgb);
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
    if(fx[29].w<0 && (fx[28].z==2 || fx[28].z==4)) {
        // Invert the same view planes as vertMain. Empty pixels and far
        // geometry share the same wind field and the same horizon radiance.
        float3 xAxis=rows[0].xyz, yAxis=rows[1].xyz;
        float3 dir=rows[3].xyz+2*delta.x*xAxis/dot(xAxis,xAxis)+2*delta.y*yAxis/dot(yAxis,yAxis);
        bool sky=z>fx[28].y*.995;
        rgb*=saturate(1-c.x*ao/16);
        c.x=0;
        rgb=campaignVisibility(rgb,-dir*z,sky);
        rgb=metered(rgb);
    }
    else if(fx[28].z==2 && z>fx[28].y*.995)
        rgb=float3(.29,.321,.348)*(.87+.19*smoothstep(-.16,.54,(uv.y-.5)*1.3));
    rgb=max(0,(rgb*saturate(1-c.x*ao/16)+a.x*bloom/16)*a.z);
    rgb=lerp(rgb,saturate((rgb*(2.51*rgb+.03))/(rgb*(2.43*rgb+.59)+.14)),a.w);
    rgb=lerp(dot(rgb,float3(.2126,.7152,.0722)).xxx,rgb,b.y);
    rgb=((rgb-.5)*b.z+.5)*(1-b.x*smoothstep(.04,.5,dot(delta,delta)));
    return float4(saturate(rgb),1);
}
#endif
