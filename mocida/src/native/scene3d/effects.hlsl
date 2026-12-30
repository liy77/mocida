// Shared with the shadow and reflection vertex shaders. Object-local Y
// already points down. Apply roll, pitch, yaw and finally translation.
cbuffer ObjectPose : register(b5) {
    float4 placement;
    float4 yawPitch;
    float2 rollSC;
};
float3 rigidRotate(float3 p) {
    float x=rollSC.y*p.x+rollSC.x*p.y;
    float y=-rollSC.x*p.x+rollSC.y*p.y;
    float z=-yawPitch.z*y+yawPitch.w*p.z;
    return float3(yawPitch.y*x+yawPitch.x*z, yawPitch.w*y+yawPitch.z*p.z, yawPitch.y*z-yawPitch.x*x);
}
// Negative placement selects a compact indexed deformation. first/count
// fit exactly in float. SV_VertexID is draw-local for DrawInstanced.
// placement.x is the first corner of this draw within the pose packet.
ByteAddressBuffer poseData : register(t4);
uint poseOffset(uint id) {
    return 4u*(uint)placement.y+24u*poseData.Load(4u*(id+(uint)placement.x));
}
float3 posedPoint(float3 p, uint id) {
    [branch] if (placement.w<0) return asfloat(poseData.Load3(poseOffset(id)));
    return placement.w==0 ? p : rigidRotate(p)+placement.xyz;
}
// END_RIGID
// Dynamic lights use the same camera, texture and world coordinates as mesh.hlsl.
cbuffer View : register(b0) { float4 rows[4]; };
cbuffer Playback : register(b2) { uint mediaFrame; };
cbuffer Effects : register(b1) { float4 fx[30]; };
Texture2D<float4> atlas : register(t0);
SamplerState linearClamp : register(s0);
#ifndef POST
Texture2D<float4> reflectionView:register(t1);
cbuffer Plane : register(b3) { float4 reflectPlane; };
#endif

// HDR radiance is stored in linear space. Only the sampled sky is compressed.
StructuredBuffer<float4> environmentMap:register(t3);
cbuffer Atmosphere : register(b4) {
    float4 environment; // exposure, cloud noise, scattering, shutter
    float4 weather; // rain density, warmth, rotation (turns), film grain
    float4 previousRows[4];
};
float3 skyRadiance(float3 dir) {
    if(environment.x<=0)return float3(.16,.21,.27);
    float2 uv=float2(.5+atan2(dir.x,-dir.z+1.e-8)*.159154943+weather.z,.5+asin(clamp(dir.y,-1.,1.))*.318309886);
    float2 p=float2(frac(uv.x)*512.,clamp(uv.y*256.-.5,0.,255.));
    uint2 lo=(uint2)p;
    uint x=(lo.x+1)&511, y=min(lo.y+1,255);
    float2 w=frac(p);
    float3 a=lerp(environmentMap[lo.y*512+lo.x].rgb,environmentMap[lo.y*512+x].rgb,w.x);
    float3 b=lerp(environmentMap[y*512+lo.x].rgb,environmentMap[y*512+x].rgb,w.x);
    float3 hdr=lerp(a,b,w.y)*environment.x;
    return hdr/(1.+hdr);
}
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
Varyings vertMain(float3 xyz:POSITION, float3 rgb:COLOR0, float2 uv:TEXCOORD0, float4 surface:TEXCOORD1, float4 detail:TEXCOORD2, float4 extra:TEXCOORD3, uint idIn:SV_VertexID) {
    xyz=posedPoint(xyz,idIn);
    if(placement.w!=0 && extra.w==1 && surface.y!=1.) {
        [branch] if (placement.w<0) extra.xyz=asfloat(poseData.Load3(poseOffset(idIn)+12));
        else extra.xyz=rigidRotate(extra.xyz*2.-1.)*.5+.5;
    }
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
    // The rear-camera mesh stores RGB in the original chart and the lens id
    // in the material. Project in homogeneous coordinates, clip before depth.
    if (surface.y<=-2200. && surface.y>=-2212.) {
        int code=int(-surface.y);
        int id=code%10;
        float3 eye=-rows[0].xyz*rows[0].w/max(dot(rows[0].xyz,rows[0].xyz),1e-9)
                  -rows[1].xyz*rows[1].w/max(dot(rows[1].xyz,rows[1].xyz),1e-9)
                  -rows[3].xyz*rows[3].w;
        if(code>=2210) xyz+=float3(-142.,4.,-10600.+.86*((220.-eye.z)/.92));
        float3 q=xyz-eye;
        q.x-=id==0?32.:(id==1?-48.:110.);
        q.z-=id==0?135.:12.;
        float side=id==1?-1.:1.;
        float2 film=float2(q.x-(id==0?0.:side*.61*q.z),q.y+.048*q.z)
                  *(id==0?float2(.92,2.87):float2(1.53,2.40));
        float3 centre=id==0?float3(19.130940,-7.960459,-32.215470):(id==1?float3(-47.398623,18.210000,-52.659649):float3(110.737158,18.210000,-51.880959));
        float3 across=id==0?float3(11.755317,0.,3.149828):(id==1?float3(6.105165,0.,-3.968305):float3(5.496482,0.,4.781655));
        float3 downPane=id==0?float3(.089102,3.934969,-.332535):(id==1?float3(-.022917,5.22,-.218039):float3(.053039,5.22,-.212728));
        float4 h=float4((eye+centre)*q.z+across*film.x+downPane*film.y,q.z);
        o.position=float4(dot(rows[0],h),-dot(rows[1],h),dot(rows[2],h)-.0003*q.z-.46,dot(rows[3],h));
        if(eye.y< -155.)o.position=float4(2,2,2,1);
        o.world=xyz;
        o.detail=float4(film,q.z,side);
    }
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
    // The final receiver-plane fade is exactly zero past this slope.
    [branch] if(slope>=.049) return 0.;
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
    int2 center=int2(floor(pixel+.5));
    // Five consecutive taps fit in two packed float4 depth records.
    // Clamp the outer two texels explicitly to avoid crossing a map row.
    [loop] for(int y=-2;y<=2;y++){
        int base=max(0,center.x-2);
        int row=clamp(center.y+y,0,size-1);
        int slot=4+((row*size+base)>>2);
        float4 a=tree[slot],b=tree[min(slot+1,3+(size*size>>2))];
        [unroll] for(int x=-2;x<=2;x++){
        int2 at=center+int2(x,y);
        float2 d=at-pixel, w=max(0,1-d*d/(radius*radius));
        int lane=(base&3)+clamp(at.x,0,size-1)-base;
        float depth=lane<4?a[lane&3]:b[lane&3];
        float delta=q.z+dot(d,dz)-depth;
        float weight=w.x*w.y;
        occluded+=weight*smoothstep(bias,bias+softness,delta);
        total+=weight;
        }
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
// Negative counts encode a depth-first BVH followed by optional facade records.
// An interior node stores the first index past its subtree in the upper bound.
float3 reflectCity(float3 origin, float3 dir) {
    uint side=(uint)(-fx[29].x), first=4+side*side/4;
    uint count=(uint)abs(tree[3].w), records=first+2*count;
    bool hierarchy=tree[3].w<0;
    float3 inv=(step(0.,dir)*2.-1.)/max(abs(dir),1.e-7);
    float day=saturate(fx[3].z), altitude=saturate(-dir.y);
    float3 horizon=lerp(float3(.29,.387,.435),float3(.61,.68,.72),day);
    float3 sky=lerp(horizon,lerp(float3(.079,.115,.166),float3(.26,.39,.49),day),smoothstep(.02,.82,altitude));
    sky*=.83+.32*wetNoise(dir.xz*(3.8/(.24+altitude))+mediaFrame*.000542);
    // Match wet surfaces and the background to the same rotated panorama.
    if(environment.x>0.) sky=lerp(sky,skyRadiance(unit(dir)),.25+.45*altitude);
    if (dir.y>=0. || dir.y<-.975) return sky;
    float best=5100.,tag=0.;
    float3 local=0.;
    uint facade=0;
    [loop]for(uint j=0;j<count;){
        float4 a=tree[first+2*j],b=tree[first+2*j+1];
        float3 u=(a.xyz-origin)*inv,v=(b.xyz-origin)*inv;
        float3 lo=min(u,v),hi=max(u,v);
        float t=max(lo.x,max(lo.y,lo.z));
        bool intersects=t<best && min(hi.x,min(hi.y,hi.z))>=max(.001,t);
        ++j;
        if(hierarchy && a.w==0.){if(!intersects)j=(uint)b.w;continue;}
        if(!intersects)continue;
        float3 scale=2./max(b.xyz-a.xyz,.0002);
        float3 p=(origin-(a.xyz+b.xyz)*.5)*scale,velocity=dir*scale;
        if(((uint)b.w & 1u)!=0u){
            float A=dot(velocity,velocity),B=dot(p,velocity),disc=B*B-A*(dot(p,p)-1.);
            if(disc<0.)continue;
            t=(-B-sqrt(disc))/max(A,1.e-14);
        }
        if(t>.001 && t<best){
            best=t; tag=a.w; local=p+velocity*t;
            facade=(uint)b.w>>1;
        }
    }
    if(tag<=0.)return sky;
    float3 q=origin+dir*best,lit=0.;
    if(tag<3.5){
        float3 wall=tag<1.5?float3(.41,.26,.19):tag<2.5?float3(.53,.49,.39):float3(.28,.39,.32);
        bool alongZ=abs(local.x)>abs(local.z);
        float2 uv=float2(alongZ?q.z:q.x,-q.y);
        if(facade!=0){
            uint face=(alongZ?0u:2u)+((alongZ?local.x:local.z)>0?1u:0u);
            float2 span=tree[records+facade-1+face].xy;
            float aa=clamp(best*.004,1.8,16.);
            lit=wall*(.159+.45*day)*(.76+.27*wetNoise(uv*.045));
            lit*=1.-.31*exp(-abs(uv.y-298.)*.086);
            [loop]for(uint k=(uint)span.x;k<(uint)span.y;++k){
                float4 pane=tree[records+k];
                float2 d=abs(uv-pane.xy),edge=d-abs(pane.zw);
                if(any(edge>aa+12.))continue;
                float sd=max(edge.x,edge.y);
                float glass=1.-smoothstep(-aa,aa,sd);
                float trim=1.-smoothstep(8.-aa,8.+aa,sd)-glass;
                float crossbar=smoothstep(1.5,3.+aa,min(d.x,d.y));
                float fabric=.82+.18*cos(d.x*.213);
                lit=lerp(lit,sky*(.14+.134*fabric)*(.31+.69*crossbar),glass)+float3(.17,.15,.12)*trim;
            }
        }else{
            float2 panel=abs(frac(uv/float2(215.,283.))-.5);
            float glass=(1.-smoothstep(.214,.24,panel.x))*(1.-smoothstep(.22,.25,panel.y));
            lit=wall*(.115+.52*day)*(.75+.25*wetNoise(q.xy*.04));
            lit=lerp(lit,sky*(.079+.18*smoothstep(.008,.026,min(panel.x,panel.y))),glass);
        }
    }else if(tag<4.5)lit=float3(.017,.023,.025)+day*.06;
    else if(tag<5.5)lit=float3(2.9,1.53,.56)*(1.-.79*day);
    else if(tag<6.5){
        float foliage=wetNoise(q.xz*.03+q.y*.018)+dot(local.xz,local.xz)*.16;
        lit=lerp(float3(.022,.039,.033)*(.66+day*3.),sky,smoothstep(.53,.86,foliage));
    }else if(tag<8.5)lit=lerp(float3(.024,.032,.04),sky*.39,smoothstep(.01,.86,-local.y));
    else if(tag<9.5)lit=float3(.062,.07,.071)+day*.23;
    else{
        float trim=1.-smoothstep(.055,.16,abs(frac(q.x*.035)-.5));
        lit=float3(.04,.054,.062)+day*.17+float3(1.,.46,.15)*(tag<10.5?.25+trim:.48*step(.58,-local.y));
    }
    return lerp(horizon*.45,lit,exp(-best*lerp(.00054,.00029,day)*.55));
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
    if(trip) return lerp(rgb,float3(.19,.27,.29),1-exp(-max(0,d-350)*.00029)*(1.-smoothstep(3600.,5700.,d)));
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
// Keep the scalar variant available for exact A/B tests of offscreen captures.
#ifndef MOCIDA_ROOM_PACKET
#define MOCIDA_ROOM_PACKET 1
#endif
#if MOCIDA_ROOM_PACKET
// The four points of the emitter are only 12 cm apart. Their depth-first
// traversals usually read the same node. Each ray has its own monotone
// cursor so a miss still jumps over exactly its own subtree. Sharing the
// next node load never changes which leaves a ray tests or their order.
float roomPacket(float3 origin, float3 offset, float3 u, float3 w) {
    float3 direction[4], inverse[4];
    float4 limit;
    [unroll] for(int j=0;j<4;j++){
        float3 delta=offset+(j<2?u:w)*((j&1)?6.:-6.);
        float3 L=unit(delta);
        direction[j]=L;
        inverse[j]=1/(L+float3(abs(L.x)<1e-8,abs(L.y)<1e-8,abs(L.z)<1e-8)*1e-7);
        limit[j]=length(delta);
    }
    uint end=(uint)fx[29].x;
    uint4 cursor=0;
    float4 strength=1;
    [loop] for(;;) {
        uint i=min(min(cursor.x,cursor.y),min(cursor.z,cursor.w));
        if(i>=end) break;
        bool4 active=cursor==i;
        float4 a=tree[i], b=tree[i+1];
        if(a.w>0) {
            [unroll] for(int j=0;j<4;j++){
                float3 first=(a.xyz-origin)*inverse[j], last=(b.xyz-origin)*inverse[j];
                float3 lo=min(first,last), hi=max(first,last);
                float entry=max(max(lo.x,lo.y),max(lo.z,0));
                float exitT=min(min(hi.x,hi.y),min(hi.z,limit[j]));
                [flatten] if(active[j]) cursor[j]=entry>exitT ? (uint)a.w : i+3;
            }
        } else {
            float3 edge=tree[i+2].xyz;
            float3 diff=origin-a.xyz;
            float3 q=cross(diff,b.xyz);
            float numerator=dot(edge,q);
            [unroll] for(int j=0;j<4;j++){
                float3 L=direction[j];
                float3 h=cross(L,edge);
                float det=dot(b.xyz,h);
                bool valid=abs(det)>=1e-7;
                det=valid?det:1.;
                float x=dot(diff,h)/det;
                float y=dot(L,q)/det;
                float t=numerator/det;
                bool hit=active[j] && valid && x>=0 && x<=1 && y>=0 && x+y<=1 && t>.002 && t<limit[j];
                [flatten] if(hit) strength[j]*=1+a.w;
                [flatten] if(active[j]) cursor[j]=i+3;
                [flatten] if(strength[j]<.01) {
                    strength[j]=0;
                    cursor[j]=end;
                }
            }
        }
    }
    return (strength.x+strength.y+strength.z+strength.w)/4;
}
#endif
float roomVisibility(float3 origin,float3 offset){
    float len=length(offset);
    float3 dir=unit(offset);
    [branch] if(fx[29].w>=0 || len<12) return visibility(origin,dir,len);
    float3 u=unit(cross(dir,abs(dir.y)>.95?float3(1,0,0):float3(0,1,0)));
    float3 w=cross(dir,u);
#if MOCIDA_ROOM_PACKET
    return roomPacket(origin,offset,u,w);
#else
    // Symmetric area emitter. Four taps keep occlusion stable as the
    // camera moves, with tight contacts and a softer distant silhouette.
    float result=0;
    [loop] for(int j=0;j<4;j++){
        float3 delta=offset+(j<2?u:w)*((j&1)?6.:-6.);
        result+=visibility(origin,unit(delta),length(delta));
    }
    return result/4;
#endif
}
// Native equivalents of the project scene-specific lighting passes.
// All inputs use the same centimetre coordinates as the authored geometry.
static const float4 memoryLight[7]={float4(-202.0,-150.0,-1112.0,475.0),float4(134.0,-205.0,-1425.0,475.0),float4(-252.0,-216.0,-2040.0,475.0),float4(241.0,-192.0,-2550.0,475.0),float4(110.0,-250.0,-855.0,670.0),float4(0.0,-176.0,-2820.0,525.0),float4(0.0,-149.0,-3670.0,530.0)};
static const float3 memoryColor[7]={float3(0.8930,0.6198,0.3502),float3(1.2455,0.8645,0.4884),float3(0.8157,0.9671,1.1625),float3(1.2455,0.8645,0.4884),float3(0.3848,0.4864,0.5826),float3(1.0440,0.5883,0.2964),float3(0.5050,0.6709,0.7446)};
float3 apartmentLight(float3 shaded,float3 albedo,float3 vWorld,float3 normal,float3 detailedNormal,float3 toCamera) {
        float room = (1.-smoothstep(-2295.,-2246.,vWorld.x))*(1.-smoothstep(4880.,4920.,vWorld.z));
        float3 bulb = float3(-2319.,-120.,4761.) - vWorld;
        float3 tv = float3(-2491.,-107.,4434.) - vWorld;
        float d = max(length(bulb),.1);
        float facing = max(0.,dot(detailedNormal,bulb/d));
        float cone = smoothstep(.32,.75,abs(bulb.y)/d);
        float pool = (1.-smoothstep(130.,360.,d))/(1.+d*d*.000069);
        float tungsten = pool*(.18+.82*facing)*(.54+cone*1.58);
        float flicker = .95+.05*sin(floor((mediaFrame/12.)*6.)*1.73);
        float screen = (1.-smoothstep(24.,320.,length(tv))) * (.24+.76*max(0.,dot(normal,normalize(tv))))*flicker;
        float3 base = albedo*.73+sqrt(max(albedo,(0.).xxx))*.27;
        float3 blue = float3(.087,.131,.215)*(1.-smoothstep(-2730.,-2390.,vWorld.x));
        float3 indirect = base*(float3(.086,.112,.167)+room*(blue + float3(.14,.27,.46)*screen
                       + float3(1.36,.73,.31)*tungsten));
        // The kitchen window and the light in the entrance are on opposite
        // sides of the counter. Keep their light away from the bedroom.
        float2 kitchenDelta=vWorld.xz-float2(-1940.,4400.);
        float kitchen=(1.-smoothstep(350.,495.,length(kitchenDelta)))*smoothstep(-2250.,-2140.,vWorld.x);
        float hall=(1.-smoothstep(134.,311.,length(vWorld.xz-float2(-1806.,4970.))))*smoothstep(4845.,4890.,vWorld.z);
        float bedroom=smoothstep(5130.,5160.,vWorld.z)*(1.-smoothstep(-2290.,-2260.,vWorld.x));
        float reading=(1.-smoothstep(66.,293.,length(vWorld-float3(-2450.,-148.,5235.))))*bedroom;
        indirect+=base*(float3(.084,.123,.173)*kitchen+float3(.192,.114,.062)*hall+float3(.27,.14,.069)*reading);
        float radial = length(bulb.xz);
        if (radial < 23. && radial > 10. && abs(bulb.y)<12.45) {
            // Translucent linen shade with a hotter centre and darker hems.
            indirect += float3(1.,.685,.365)*(.63+.30*exp(-bulb.y*bulb.y*.011))*(.61+.48*base);
        }
        float2 seat = abs(vWorld.xz-float2(-2491.,4782.))-float2(120.,39.);
        float2 table = abs(vWorld.xz-float2(-2483.,4607.))-float2(73.,42.);
        float under = min(length(max((0.).xx,seat)),length(max((0.).xx,table)));
        float contact = (1.-smoothstep(0.,34.,under))*(1.-smoothstep(1.,11.,abs(vWorld.y)));
        float3 halfDir = normalize(bulb/d+normalize(toCamera));
        indirect += float3(.22,.13,.067)*pow(max(dot(detailedNormal,halfDir),0.),24.)*pool*room;
        shaded = (indirect+min(shaded,base)*float3(.043,.055,.074))*(1.-.58*contact);
    return shaded;
}
float3 memoryLightPass(float3 shaded,float3 albedo,float3 vWorld,float3 normal,float3 detailedNormal,float3 toCamera){
        float3 pos=vWorld;
        float depth=length(toCamera);
        float3 dir=-toCamera/max(depth,.001);
        float3 paint=lerp(albedo,sqrt(max((0.).xxx,albedo)),.36);
        float inTunnel=1.-smoothstep(-2850.,-2660.,pos.z);
        float floorMask=smoothstep(.55,.94,abs(normal.y))*(1.-smoothstep(5.,11.,abs(pos.y)));
        float street=smoothstep(-2740.,-2695.,pos.z)*(1.-smoothstep(-1440.,-1350.,pos.z));
        float wet=floorMask*street*(1.-smoothstep(236.,263.,abs(pos.x)));
        float grain=wetNoise(pos.xz*float2(.043,.17));
        float3 ambient=lerp(float3(.24,.33,.46),float3(.105,.146,.173),inTunnel);
        float3 reflectance=(0.).xxx;
        float3 light=ambient*(.76+.24*abs(normal.y));
        float3 glow=(0.).xxx;
        for (int j=0;j<7;j++){
            float3 d=memoryLight[j].xyz-pos;
            float radius=memoryLight[j].w;
            float dist=length(d);
            float3 col=memoryColor[j];
            float atten=pow(max(0.,1.-dist*dist/(radius*radius)),2.);
            light+=col*atten*(.31+.69*abs(dot(detailedNormal,d/max(1.,dist))));
            float3 h=normalize(d/max(dist,1.)-dir);
            reflectance+=col*pow(abs(dot(detailedNormal,h)),16.)*atten*wet*(.15+.25*grain);
            if(j<4){
                float3 bulb=d;
                float s=memoryLight[j].y/-218.;
                bulb.y-=81.*s;
                bulb.x-=sign(bulb.x)*30.*s;
                glow+=col*(1.-smoothstep(14.*s,21.*s,length(bulb)))*1.65;
                float3 eye=bulb-dir*depth;
                float along=clamp(dot(eye,dir),0.,depth);
                float3 offset=eye-dir*along;
                glow+=col*(.27/(1.+.003*dot(offset,offset)))*smoothstep(20.,65.,along);
            }
        }
        float seam=1.-smoothstep(0.,26.,abs(abs(pos.x)-166.));
        float ao=1.-.58*seam*inTunnel*floorMask;
        float mist=1.-exp(-depth*.00051);
        float3 lit=paint*light*ao+reflectance+.12*shaded;
        shaded=lerp(lit,lerp(float3(.168,.222,.267),float3(.069,.101,.13),inTunnel),mist)+glow;
    return shaded;
}
float3 streetLampPass(float3 shaded,float3 albedo,float3 vWorld,float3 normal,float3 detailedNormal,float3 toCamera,float daylight) {
    if (vWorld.z>2290. && vWorld.z<2820. && vWorld.y> -514. && vWorld.x<1740.) {
        float3 p=vWorld;
        float2 anchor=p.x< -4360.?float2(-5142,2425):p.x< -2890.?float2(-3568,2385):
                    p.x< -1360.?float2(-2132,2355):p.x<0.?float2(-868,2300):float2(1088,2350);
        float3 lamp=float3(anchor.x,-202.,anchor.y+9.);
        float3 q=p-lamp;
        float r=length(q);
        float night=lerp(1.,.18,daylight);
        float power=anchor.x== -868.?night*.32:0.;
        float3 amber=anchor.x>0.?float3(.97,.77,.52):float3(1.,.586,.264);
        float beam=power*fixtureWash(p,detailedNormal,lamp+float3(0.,4.,22.),372.);
        float wash=exp(-r*.013)*power;
        if(r<372. && q.z> -17.){
            float3 diffuse=clamp(albedo,.02,.78);
            shaded+=amber*((diffuse+.058)*beam*.85+.089*wash);
            if(all(abs(q-float3(0.,0.,-3.5))<float3(8.,14.,5.))){
                float lens=smoothstep(.37,.62,diffuse.r);
                shaded+=amber*power*(.09+.76*lens);
            }
            if(normal.y<-.72){
                float3 lightDir=normalize(lamp-p);
                float lobe=max(0.,dot(reflect(-normalize(toCamera),detailedNormal),lightDir));
                shaded+=amber*power*pow(lobe,14.)*.24*(1.-smoothstep(195.,372.,r));
            }
        }
    }
    return shaded;
}

// Never Sent gallery_light.glsl and vn_environment.glsl. Keep signed noise cells.
float stationNoise(float2 p) {
    float2 cell = floor(p);
    float2 w = frac(p);
    w = w * w * (3.0 - 2.0 * w);
    // Four corners use two distinct X values and two distinct Y values.
    // Keep the signed cell conversion and the order of interpolation.
    uint2 lo = (uint2)(int2)cell;
    uint2 hi = (uint2)(int2)(cell + 1.);
    uint2 x = uint2(lo.x, hi.x) * 0x8da6b343u;
    uint2 y = uint2(lo.y, hi.y) * 0xd8163841u;
    uint4 bits = x.xyxy ^ y.xxyy;
    bits ^= bits >> 13;
    bits *= 0x85ebca6bu;
    bits ^= bits >> 16;
    float4 h = (float4)(bits & 0x00ffffffu) / 16777216.0;
    return lerp(lerp(h.x,h.y,w.x), lerp(h.z,h.w,w.x), w.y);
}
// Nearest tube in each run, in centimetres. These are local bounce terms
// and a reflected lobe for the damp slab, not extra scene point lights.
// June optics from NeverSent face_detail.glsl. The auxiliary UV pair stays in source texels.
float faceOval(float2 q,float2 radii) {
    float2 d=q/radii;
    return exp(-dot(d,d));
}

float3 juneCornea(float3 lit,float3 pigment,float2 st,float3 n,float3 view,float closeUp) {
    float3 weights=float3(.2126,.7152,.0722);
    float energy=dot(max(lit,(0.).xxx),weights);
    float2 q=(st-float2(1652.,1948.))/80.;
    q.y=q.y*(q.y<0.?1.27:1.081)+.012;
    q*=.994;
    float r=length(q);
    float sclera=smoothstep(.59,.65,r);
    float base=dot(pigment,weights);
    float exposure=energy/max(base,.12);
    float eyeLight=smoothstep(.042,.29,exposure);
    float facing=clamp(dot(n,view),0.,1.);
    float3 source=normalize(float3(-.39,-.66,.23)+view*.82);
    float lobe=max(0.,dot(n,normalize(view+source)));
    // The cornea is a shallow mesh. Resolve the soft window catchlight in
    // eye space as well as on its normal, so both the gaze and view move it.
    float2 window=float2(-.211,-.171)+float2(.14*view.x,.13*view.y);
    float aa=clamp(length(fwidth(q)),.02,.32);
    float catchlight=faceOval(q-window,float2(.103,.086)+aa*.34);
    // Blue-grey iris with diffuse lower reflection and a soft limbal ring.
    float rim=faceOval(float2(r-.559,0.),float2(.049+.17*aa,1.));
    float lower=smoothstep(-.37,.43,q.y);
    float contact=1.-smoothstep(-.53,-.18,q.y);
    float wetEdge=faceOval(q-float2(.24,-.086),float2(.052+.12*aa,.032+.19*aa));
    // Keep highlights inside the visible pupil at grazing angles. Fade
    // out the reflection as the far eye disappears behind the bridge.
    float coating=(.91*catchlight+pow(lobe,62.)*.055+.14*wetEdge)
        *smoothstep(.015,.51,facing)*(.79+.21*facing);
    float fresnel=.015*(1.-facing)*(1.-facing);
    float iris=smoothstep(.263,.34,r)*(1.-smoothstep(.49,.589,r));
    float3 accurateTint=pigment*(energy/max(base,.05));
    float3 diffuse=lerp(lit,accurateTint,lerp(.31,.67,sclera));
    diffuse+=closeUp*eyeLight*pigment*(.314*iris+.205*sclera)*(.66+.34*facing);
    diffuse=lerp(diffuse,diffuse*float3(1.04,1.02,.96),closeUp);
    diffuse+=float3(.035,.039,.038)*eyeLight*sclera*closeUp;
    float visible=eyeLight*lerp(.72,1.,closeUp);
    // Reconstruct a round iris on the taller opening. Keep the source
    // pigment at the corners and attenuate fine radial detail in the distance.
    float fibre=stationNoise(float2(atan2(q.y,q.x+.00001)*7.1,r*5.))-.5;
    float3 blue=lerp(float3(.085,.106,.122),float3(.249,.313,.344),lower);
    // A muted inner ring keeps the iris readable under the upper lid.
    blue=lerp(blue,float3(.326,.272,.201),.47*(1.-smoothstep(.30,.405,r)));
    float rings=stationNoise(float2(atan2(q.y,q.x+.00001)*15.3,r*3.2))-.5;
    blue*=1.+(.61*fibre+.44*rings)*(1.-smoothstep(.048,.148,aa));
    blue=lerp(blue,float3(.058,.061,.069),smoothstep(.447,.562,r));
    blue=lerp(float3(.022,.023,.027),blue,smoothstep(.245-aa*.45,.291+aa*.45,r));
    float3 white=lerp(float3(.389,.337,.331),float3(.562,.521,.498),lower);
    float3 eye=lerp(blue,white,smoothstep(.54-aa*.51,.56+aa*.51,r));
    diffuse=lerp(diffuse,eye,visible*(1.-smoothstep(.63,1.09,abs(q.x))));
    diffuse+=visible*(float3(.044,.049,.048)*iris*lower+float3(.022,.017,.014)*sclera);
    float damp=faceOval(float2(q.x,q.y+.43),float2(1.30,.24));
    float curve=sqrt(max(.0,1.-q.x*q.x*.52));
    float lidShadow=(1.-smoothstep(.05,.35,q.y+.70*curve));
    float innerLine=1.-smoothstep(.015,.095+aa*.35,abs(q.y+.667*curve));
    diffuse=lerp(diffuse,diffuse*float3(.91,.91,.89),visible);
    diffuse*=1.-visible*(.125*rim+.086*(1.-lower)+.12*contact+.08*damp
             +.22*lidShadow+.19*innerLine);
    // Occlusion at the inferior rim anchors the globe in the socket.
    diffuse*=1.-visible*.32*smoothstep(.29,.55,q.y/max(curve,.38));
    float margin=q.y+.401*curve;
    float shade=1.-smoothstep(.015,.55,margin);
    float lash=1.-smoothstep(-.056,.089+aa*.32,margin);
    diffuse*=1.-visible*(.29*shade+.36*lash+.31*smoothstep(.58,1.23,abs(q.x)));
    // A narrow, filtered tear meniscus joins the corneal cap to the
    // lower lid. It follows the sloping corner and disappears at distance.
    float edgeY=.54*pow(max(.001,1.-q.x*q.x*.70),.79);
    float edgeMask=1.-smoothstep(.72,1.14,abs(q.x));
    float moisture=faceOval(float2(q.y-edgeY+.037,0.),float2(.032+.43*aa,1.))*edgeMask;
    float3 eyeColor=diffuse*(1.-.067*visible);
    eyeColor=lerp(eyeColor,float3(.43,.309,.276),visible*.54*smoothstep(edgeY-.065,edgeY+.04,q.y));
    return eyeColor+visible*(closeUp*coating+fresnel+.136*moisture)*float3(.90,.89,.87);
}

float3 juneFibreSheen(float3 view, float streak, float rough,float3 vWorldRaw,float3 vSmoothNormal,float2 vRawUv,float3 vColor) {
    float2 across=float2(ddx(vRawUv.x),ddy(vRawUv.x));
    float3 axis=ddy(vWorldRaw)*across.x-ddx(vWorldRaw)*across.y;
    float sq=dot(axis,axis);
    axis*=rsqrt(max(sq,1.e-20));
    // The outline and the loose hairs use the same optical model. The
    // normal interpolates across the guide joints. Reject a tilted tangent
    // on very narrow triangles, where the UV derivative spans a whole lock.
    float3 n=vSmoothNormal*rsqrt(max(1.e-9,dot(vSmoothNormal,vSmoothNormal)));
    float coherence=1.-smoothstep(.08,.59,abs(dot(n,axis)));
    float3 tangent=axis-.91*dot(n,axis)*n;
    tangent*=rsqrt(max(1.e-9,dot(tangent,tangent)));
    float3 key=normalize(float3(-.62,-.82,.55));

    float footprint=length(across)*(vRawUv.x>300.?2.:820.);
    float resolved=1.-smoothstep(.10,.93,footprint);
    float env=dot(max(vColor,(0.).xxx),float3(.2126,.7152,.0722));
    float3 hue=lerp((1.).xxx,clamp(vColor/max(.12,env),(.55).xxx,(1.46).xxx),.25);
    float exposure=smoothstep(.004,.18,env)*clamp(.48+.64*env,.28,1.08);
    float3 halfKey=view+key;
    halfKey*=rsqrt(max(.001,dot(halfKey,halfKey)));
    float3 halfFill=view+float3(.83,-.37,.14);
    halfFill*=rsqrt(max(.001,dot(halfFill,halfFill)));
    // Project gravity onto the smoothed surface of hanging locks. At the
    // crown keep the swept guide direction. This avoids sudden changes
    // of gloss at the edges of the long ribbon segments.
    float3 fall=float3(0.,1.,0.)-n*n.y;
    fall*=rsqrt(max(.00001,dot(fall,fall)));
    if(dot(fall,tangent)<0.) fall=-fall;
    float hanging=smoothstep(.42,.89,abs(tangent.y));
    tangent=lerp(tangent,fall,.62*hanging*(1.-abs(n.y)));
    tangent*=rsqrt(max(.00001,dot(tangent,tangent)));
    float incident=dot(tangent,halfKey);
    float returnLight=dot(tangent,halfFill);
    // Broaden the cool specular band as fibres merge. Limit fine glints to
    // well resolved guides. The reflected window traverses the crown as
    // the character turns. Its skirt picks up pigment from the shaft.
    float directional=abs(dot(n,halfKey));
    float facing=clamp(abs(dot(n,view)),0.,1.);
    float silk=exp2(-lerp(10.,31.-17.*rough,resolved)*incident*incident);
    float haze=exp2(-4.9*incident*incident);
    float soft=exp2(-10.*returnLight*returnLight);
    float detail=coherence*resolved;
    float fibres=lerp(.78,.33+1.32*streak,resolved);
    float window=smoothstep(.54,1.,directional);
    float surface=smoothstep(.08,.48,facing);
    float3 reflection=float3(.085,.081,.080)*silk*window*(.26+.74*detail)
                  +float3(.083,.066,.059)*haze*(.55+.45*window)
                  +float3(.065,.047,.041)*soft*(.45+.55*detail);
    // Grazing reflection from a broad side source on hanging locks.
    // Attenuate at the silhouette and when the ribbon is sub-pixel.
    float lateral=abs(dot(n,halfFill));
    float sideGlow=smoothstep(.65,.995,lateral)*smoothstep(.10,.41,facing);
    float grazing=1.-smoothstep(.08,.82,facing);
    reflection+=float3(.045,.040,.038)*sideGlow*hanging*(.46+.54*detail);
    reflection+=float3(.041,.034,.030)*grazing*(.62+.38*window);
    return reflection*hue*exposure*fibres*lerp(.60,1.,resolved)*(.69+.31*surface)
         *smoothstep(1.e-20,1.e-16,sq);
}

float3 juneHairColor(float3 view,float streak,float along,float3 world,float3 normal,float2 uv,float3 vColor){
    float irradiance=dot(max(vColor,(0.).xxx),float3(.2126,.7152,.0722));
    float light=smoothstep(.004,.23,irradiance);
    float3 dye=float3(.104,.071,.060)*lerp(.64,1.36,streak);
    float3 sheen=juneFibreSheen(view,streak,.35+.16*along,world,normal,uv,vColor);
    return dye*(.38+.62*light)*(.87+.22*smoothstep(.02,.8,along))+sheen;
}

float3 juneSkinLight(float3 color,float2 mm,float3 n,float3 view,float light) {
    float3 key=normalize(.86*view+float3(-.71,-.86,.12));
    float3 h=normalize(view+key);
    float diffuse=clamp(.38+.62*dot(n,key),0.,1.);
    float gloss=clamp(dot(n,h),0.,1.);
    float x=abs(mm.x), y=mm.y;
    float malar=faceOval(float2(x-33.,y-19.),float2(24.,14.));
    float bridge=faceOval(float2(x,y-25.),float2(11.,24.));
    float brow=smoothstep(14.,55.,-y+.26*x);
    float grain=stationNoise(mm*1.24)-.5;
    float resolved=1.-smoothstep(.38,1.56,length(fwidth(mm)));
    float speckle=smoothstep(.71,.94,stationNoise(mm*.61));
    float pore=resolved*(.039*grain-.056*speckle*malar);
    float oil=(.027+.039*malar+.031*bridge)*(1.+.39*resolved*grain);
    float reflectance=oil*(.51*pow(gloss,17.)+.49*pow(gloss,56.));
    // Attenuate under the fringe and soften the falloff into the throat.
    float mask=(1.-smoothstep(48.,83.,x))*(1.-smoothstep(73.,113.,y+.004*x*x));
    float3 fill=lerp(float3(.651,.666,.704),float3(1.076,1.063,1.056),diffuse);
    // Diffuse colour of thin skin on the cheek and the underside of the nose.
    float alar=faceOval(float2(x-8.,y-38.),float2(7.,6.));
    float hollow=faceOval(float2(x-41.,y-42.),float2(20.,16.));
    float tissue=clamp((color.r-color.g)*6.,0.,1.);
    float3 skin=color*fill*(1.+pore-.081*hollow)+light*reflectance*float3(1.,.92,.86);
    skin+=light*tissue*(.85*malar+.54*alar)*float3(.024,-.006,-.004);
    return lerp(color,skin,mask)*(1.-.18*brow);
}

// June's moving body uses one atlas for the oxblood jacket, denim, tee
// and hands. The hands must keep the skin response, even at low sanity.
float3 juneGarment(float3 lit, float3 received, float3 pigment, float2 st,
                 float3 n, float3 view, float closeUp,float3 vColor) {
    const float3 weights = float3(.2126, .7152, .0722);
// June's U tile 2 contains only the fingers and palm. Their narrow gaps
    // receive warm indirect light. Keep the local light colour but attenuate
    // triangle-scale contrasts from the directional and contact passes.


    float base = dot(weights, pigment);
    float dark = 1.-smoothstep(.32,.46,pigment.g);
    float jacket = dark*smoothstep(.043,.105,pigment.r-pigment.g)
                       *smoothstep(-.012,.013,pigment.b-pigment.g);
    float denim = dark*smoothstep(.032,.095,pigment.b-pigment.r);
    // The two large tee panels meet at the sternum. The original necklace
    // stays in the print; avoid picking out the desaturated fingers as cotton.
    bool front = (st.x<215. && st.y>701. && st.y<918.)
              || (st.x>1108. && st.x<1236. && st.y>706. && st.y<975.);
    float cotton = front ? smoothstep(.36,.59,base)*(1.-smoothstep(.049,.115,pigment.r-pigment.g)) : 0.;
    float weave=closeUp*(1.-smoothstep(.85,2.4,length(fwidth(st))));
    float mask = max(cotton,max(jacket,denim));
    if(mask < .001) return received;

    float energy = dot(lit,weights);
    float light = smoothstep(.012,.22,energy/max(.07,base));
    float up = clamp(.54-.41*n.y,.14,1.);
    float edge = 1.-clamp(dot(n,view),0.,1.);
    float grazing = edge*edge;
    // Broad reflection from the sky on finished leather; woven indigo gets
    // a softer, less directional return. Never add light in a black room.
    float3 sky = float3(.82,.92,1.07)*light;
    float nap = stationNoise(st*.29)-.5;
    float3 coat = lit*(1.06+.028*closeUp*nap)
              + sky*(.017+.039*up+.034*grazing)*(.76+.21*nap)*(.44+pigment.r);
    // Preserve the leather dye in indirect light. Break up the broad
    // reflection with the existing embossed grain and shoulder folds.
    float ambient=smoothstep(.01,.19,dot(max(vColor,(0.).xxx),weights));
    float3 h=normalize(view+float3(-.46,-.78,.25));
    float spec=pow(max(0.,dot(n,h)),14.);
    float3 reflected=(.033+.064*spec+.042*grazing)*float3(.94,.89,.88);
    float grain=stationNoise(st*.67)-.5;
    float pigmentValue=clamp(dot(pigment,weights),.045,.52);
    float3 wine=float3(1.36,.52,.44)*pigmentValue;
    float3 dyed=wine*(.51+.15*up+.06*closeUp*grain);
    coat=lerp(coat,dyed,.47*ambient);
    coat+=ambient*(pigment*float3(.27,.108,.064)+reflected*(.47+.31*nap));
    // A broad reflection runs along the sleeve as the elbow flexes.
    // Keep the dye readable between the specular highlights.
    float fold=pow(max(0.,dot(n,h)),6.);
    coat+=ambient*(pigment*float3(.102,.074,.081)
         + float3(1.,.89,.81)*(.010+.032*fold+.014*grazing)*(.89+.22*nap));
    // The grain scatters the broad reflection across the rolled sleeve.
    coat*=float3(.89,.77,.73)*(.87+.19*up);
    coat+=sky*(.061*spec+.035*fold)*(.71+.33*nap+.29*weave*grain);
    float3 jeans=lit*1.035+sky*(.006+.011*up+.014*grazing);
    // Diffuse return on the weave. Attenuate threads below a pixel.
    jeans+=ambient*pigment*(.145+.06*up+.045*nap*weave);
    // Soft cotton carries diffuse light across the UV cut, not the oil
    // reflection used on the hands and face.
    float3 diffuse = pigment*float3(1.,.995,.982)*(.40+.13*up);
    float3 tee=lerp(lit,diffuse,.65*light);
    tee+=ambient*pigment*(.114+.042*up+.023*weave*grain);
    float3 response = lerp(lerp(coat,jeans,denim),tee,cotton);
    return lerp(received,response,mask);
}

float3 refugeLight(float3 shaded,float3 albedo,float3 vWorld,float3 detailedNormal,float3 shadingCamera){
// Reading lights in the campaign's dedicated interiors, centimetres, Y down.
float3 lamp = (-50000.).xxx;
float3 doorGlow = (-50000.).xxx;
float2 pane = (-50000.).xx;
float2 inward = float2(0.,1.);
float3 tint = float3(1.,.60,.29);
float bedOcclusion = 0.;
bool interior = shadingCamera.x < -10000.;
if (interior) {
    float3 desk = (-50000.).xxx;
    float4 bedFootprint = (-50000.).xxxx;
    bool paneAcross = false;
    // BEGIN plans
    if (abs(shadingCamera.x - (-10900.)) < 330.) {
        lamp = float3(-11163.,-169.,1889.);
        inward = float2(1.,0.);
        doorGlow = float3(-10783.,-166.,2219.);
        tint = float3(1.,.69,.4);
        desk = float3(-10847.,-118.,1782.);
        bedFootprint = float4(-11047.,1897.,98.,46.);
        pane = float2(-10877.,1722.); paneAcross = true;
    }
    if (abs(shadingCamera.x - (-13600.)) < 330.) {
        lamp = float3(-13418.,-155.,1820.);
        inward = float2(0.,1.);
        doorGlow = float3(-13539.,-166.,2230.);
        tint = float3(1.,.52,.22);
        desk = float3(-13742.,-119.,1768.);
        bedFootprint = float4(-13414.,1941.,46.,98.);
    }
    if (abs(shadingCamera.x - (-14500.)) < 330.) {
        lamp = float3(-14785.,-148.,2026.);
        inward = float2(1.,0.);
        doorGlow = float3(-14446.,-166.,2185.);
        tint = float3(.95,.78,.44);
        desk = float3(-14328.,-113.,1960.);
        bedFootprint = float4(-14667.,2019.,98.,46.);
    }
    if (abs(shadingCamera.x - (-15400.)) < 330.) {
        lamp = float3(-15254.,-165.,1771.);
        inward = float2(-1.,0.);
        doorGlow = float3(-15308.,-166.,2289.);
        tint = float3(1.,.71,.36);
        desk = float3(-15557.,-120.,1936.);
        bedFootprint = float4(-15371.,1766.,98.,46.);
    }
    if (abs(shadingCamera.x - (-16300.)) < 330.) {
        lamp = float3(-16189.,-177.,1713.);
        inward = float2(0.,1.);
        doorGlow = float3(-16225.,-166.,2281.);
        tint = float3(1.,.65,.38);
        desk = float3(-16401.,-177.,1801.);
        bedFootprint = float4(-16184.,1837.,46.,98.);
        pane = float2(-16478.,1868.);
    }
    if (abs(shadingCamera.x - (-17200.)) < 330.) {
        lamp = float3(-16941.,-157.,2050.);
        inward = float2(-1.,0.);
        doorGlow = float3(-17180.,-166.,2229.);
        tint = float3(.94,.71,.43);
        desk = float3(-17346.,-183.,1825.);
        bedFootprint = float4(-17000.,2010.,46.,98.);
    }
    if (abs(shadingCamera.x - (-18100.)) < 330.) {
        lamp = float3(-18249.,-144.,2010.);
        inward = float2(1.,0.);
        doorGlow = float3(-18027.,-166.,2253.);
        tint = float3(.82,.82,.62);
        desk = float3(-18067.,-116.,1804.);
        bedFootprint = float4(-18193.,1952.,46.,98.);
    }
    if (abs(shadingCamera.x - (-19900.)) < 330.) {
        lamp = float3(-20018.,-174.,1761.);
        inward = float2(0.,1.);
        doorGlow = float3(-19849.,-166.,2252.);
        tint = float3(1.,.43,.26);
        desk = float3(-19821.,-147.,1807.);
        bedFootprint = float4(-20022.,1890.,46.,98.);
        pane = float2(-19627.,2008.);
    }
    if (abs(shadingCamera.x - (-20800.)) < 330.) {
        lamp = float3(-20518.,-162.,1857.);
        inward = float2(-1.,0.);
        doorGlow = float3(-20789.,-166.,2170.);
        tint = float3(1.,.56,.28);
        desk = float3(-20970.,-184.,1758.);
        bedFootprint = float4(-20640.,1859.,98.,46.);
    }
    // END plans
    // The bookbinder's bay window and the luggage counter face different streets.
    if (abs(shadingCamera.x + 21700.) < 330.) {
        lamp = float3(-21963.,-169.,1889.);
        inward = float2(1.,0.);
        doorGlow = float3(-21583.,-166.,2219.);
        tint = float3(1.,.61,.32);
        desk = float3(-21648.,-118.,1783.);
        pane = float2(-21677.,1722.); paneAcross = true;
    }
    if (abs(shadingCamera.x + 22600.) < 330.) {
        lamp = float3(-22718.,-155.,1761.);
        inward = float2(0.,1.);
        doorGlow = float3(-22549.,-166.,2252.);
        tint = float3(.45,.79,1.);
        desk = float3(-22510.,-125.,1801.);
        pane = float2(-22327.,2008.);
    }
    if (abs(shadingCamera.x + 23500.) < 330.) {
        lamp = float3(-23763.,-169.,1889.);
        inward = float2(1.,0.);
        doorGlow = float3(-23383.,-166.,2219.);
        tint = float3(1.,.84,.46);
        desk = float3(-23448.,-118.,1783.);
        pane = float2(-23477.,1722.); paneAcross = true;
    }
    if (abs(shadingCamera.x + 24400.) < 330.) {
        lamp = float3(-24518.,-155.,1761.);
        inward = float2(0.,1.);
        doorGlow = float3(-24349.,-166.,2252.);
        tint = float3(1.,.15,.09);
        desk = float3(-24584.,-127.,1990.);
        pane = float2(-24127.,2008.);
    }
    if (abs(shadingCamera.x + 25300.) < 330.) {
        lamp = float3(-25080.,-115.,1977.);
        inward = float2(-1.,0.);
        desk = float3(-25520.,-115.,1976.);
        doorGlow = float3(-25249.,-166.,2252.);
        pane = float2(-25027.,2008.);
        tint = float3(.46,.73,.87);
    }
    if (abs(shadingCamera.x + 26200.) < 330.) {
        lamp = float3(-25927.,-158.,2008.);
        inward = float2(-1.,0.);
        desk = float3(-26422.,-118.,2011.);
        doorGlow = float3(-26149.,-166.,2252.);
        pane = float2(-25927.,2008.);
        tint = float3(.76,.89,.81);
    }
    // Soft contact shadow under the frame. Project only to the floor and rug.
    float2 bedGap = max(abs(vWorld.xz-bedFootprint.xy)-bedFootprint.zw+5.,(0.).xx);
    bedOcclusion = (1.-smoothstep(0.,37.,length(bedGap)))*(1.-smoothstep(1.2,5.,abs(vWorld.y)));
    // Gentle indirect light, a blue return through the wet panes, and warm pools on the linen.
    shaded = shaded*.41 + albedo*float3(.136,.132,.143);
    // Soft light along the spines. The pulled books sit closer to the edge.
    if (abs(shadingCamera.x + 21700.) < 330.) {
        float3 shelfOffset = vWorld - float3(-21525.,-172.,2017.);
        float band = (1. - smoothstep(10.,96.,abs(shelfOffset.x)))
                   * (1. - smoothstep(150.,230.,abs(shelfOffset.z)))
                   * (1. - smoothstep(79.,175.,abs(shelfOffset.y)));
        float rim = 1.-smoothstep(-5.,11.,shelfOffset.x);
        shaded += band * float3(1.,.80,.56) * (.39+.32*rim) *
                  (sqrt(max((0.).xxx,albedo))+.56*albedo+.042);
    }
    // Keep the silhouettes of the pawned objects legible against the wet glass.
    if (abs(shadingCamera.x + 26200.) < 330.) {
        float3 rack = abs(vWorld - float3(-26003.,-97.,2008.));
        float light = (1.-smoothstep(14.,79.,rack.x))*(1.-smoothstep(133.,188.,rack.z))
                    * (1.-smoothstep(21.,68.,rack.y));
        shaded += light * float3(1.,.76,.47) * (.42*sqrt(max(albedo,(0.).xxx))+.62*albedo+.035);
    }
    float reach = distance(vWorld.xz, lamp.xz);
    float wash = 1.-smoothstep(80.,430.,reach);
    shaded += (float3(.025,.027,.036)+tint*.18*wash)*sqrt(max(albedo,(0.).xxx));
    float bookLight = distance(desk,vWorld);
    shaded += float3(1.,.73,.36)*(.37*sqrt(max(albedo,(0.).xxx))+albedo)*
        (1.-smoothstep(20.,267.,bookLight))/(1.+bookLight*bookLight*.00013);
    if(bookLight < 15. && (lamp.x == -13418. || lamp.x == -15254. || lamp.x == -11163.)) shaded += float3(.66,.51,.22)*smoothstep(.24,.57,albedo.r);
    float2 glassDist = abs(vWorld.xz-pane);
    if (paneAcross) glassDist=glassDist.yx;
    if (glassDist.x < 5. && glassDist.y < 52. && abs(vWorld.y+153.) < 62.)
        shaded += float3(.10,.19,.27)*smoothstep(.13,.5,albedo.b);
    shaded += float3(.12,.21,.31)*sqrt(max(albedo,(0.).xxx))*(1.-smoothstep(40.,290.,distance(vWorld.xz,pane)));
}
float3 entrance = vWorld-doorGlow;
if (dot(entrance,entrance)<50000.) {
    float radius = length(entrance);
    shaded += float3(1.,.59,.25)*(.23*sqrt(max(albedo,(0.).xxx))+albedo)*1.48*(1.-smoothstep(4.,203.,radius))/(1.+radius*radius*.00013);
    if(radius<19.)shaded+=float3(1.,.77,.42)*smoothstep(.26,.54,albedo.r);
}
float3 offset = vWorld - lamp;
float front = dot(offset.xz,inward);
float side = dot(offset.xz,inward.yx);
if (front > -6. && dot(offset,offset) < 151321.) {
    float3 fromLamp = float3(inward.x,0.,inward.y) * 29. - offset;
    float d = length(fromLamp);
    float falloff = (1.-smoothstep(145.,389.,d)) / (1.+d*d*.00018);
    float facing = max(0.,dot(detailedNormal,fromLamp/max(1.,d)));
    float pool = falloff*(.42+1.55*facing)*(.75+.25*smoothstep(-64.,80.,offset.y));
    shaded += tint * pool * (.24*sqrt(max(albedo,(0.).xxx))+1.05*albedo);
    // Keep the dark guard in front of the milky glass.
    if (front > 1. && front < 18. && abs(side)<13. && abs(offset.y)<23.) {
        float porcelain = smoothstep(.24,.58,albedo.r);
        shaded += float3(1.,.84,.56)*porcelain*1.12;
    }
}
shaded *= 1.-.56*bedOcclusion;

return shaded;
}

float3 stationLight(float3 c, float3 paint, float3 p, float3 n, float3 eye, int material) {
    bool cistern = p.x>9400. && p.x<18600. && p.z<60. && p.z>-11000.;
    // Separately modelled sockets and fluorescent tubes. The sleeves
    // use their geometric position along the tube instead of atlas UVs.
    if (material == 654) return lerp(float3(.11,.09,.07),float3(.24,.25,.23),stationNoise(p.xz*.38+p.y*.07)) * (.68+.32*abs(dot(n,unit(eye-p))));
    if (material == 656) return float3(.245,.26,.25);
    if (material == 655 || material == 658) {
        float3 temp = (material==655 && p.x<4900.) ? float3(1.03,1.42,1.33) : float3(1.49,1.18,.77);
        float cap = cistern ? smoothstep(45.,54.,abs(p.x-11000.-3000.*floor((p.x-9500.)/3000.))) : 0.;
        return temp*(.72+.28*abs(dot(n,unit(eye-p))))*(1.-.59*cap);
    }
    if (cistern) {
        // Local fixture, reflected streak, and high-water mark. Constant work per fragment.
        float2 cell = floor(float2(p.x-9500.,-p.z)/float2(3000.,2700.));
        float2 centre = float2(11000.,-1350.) + cell*float2(3000.,-2700.);
        float2 q = p.xz-centre;
        bool cold = fmod(cell.x+cell.y,2.)<.5;
        float3 tube = cold ? float3(.39,.81,.83) : float3(1.,.62,.32);
        float3 d = float3(q.x,p.y+265.,abs(q.y)-204.);
        d.x -= clamp(d.x,-70.,70.);
        float pool = exp(-dot(d,d)*.000009);
        float facing = .38+.62*abs(dot(n,d))*rsqrt(dot(d,d)+1.);
        // Reflected spill from the fluorescents and the low emergency lights.
        float2 edge = abs(q)-float2(834.,770.);
        float secondary = exp(-dot(edge,edge)*.000009);
        float stain = .52+.48*stationNoise(p.xz*.015+p.y*.012);
        float vertical = 1.-abs(n.y);
        float reach = exp(-dot(q,q)*.00000165);
        float3 fill = float3(.11,.138,.18)+tube*(.12*reach+.37*pool*facing);
        fill += secondary*float3(.21,.17,.12)*stain;
        c = max(c,paint*fill) + fill*(.064+.022*vertical);
        c += tube*pool*facing*(.07+.18*c);
        if (material==695) {
            float salt = stationNoise(p.xz*.027);
            float tide = smoothstep(-91.,-85.,p.y+salt*10.);
            c *= lerp(float3(1.,1.,1.),float3(.47,.59,.54),tide);
            float stripe = 1.-smoothstep(7.,9.,abs(p.y+126.));
            c = lerp(c,c*tube*2.1,stripe*smoothstep(.12,.45,salt));
        }
        if (material==393 && p.y> -1.) {
            float wet = smoothstep(.36,.62,.68*stationNoise(p.xz*.008)+.32*stationNoise(p.xz*.038));
            float2 hit = q+265.*(p.xz-eye.xz)/max(1.,p.y-eye.y);
            hit.x -= clamp(hit.x,-72.,72.);
            hit.y = abs(hit.y)-204.;
            c *= 1.-wet*.32;
            c += tube*wet*(.38*exp(-dot(hit,hit)*.00019)+.1*pool);
        }
        // Blue skylight from the access shaft, with a warm core below each tube.
        // Retain specular peaks and the torch instead of compressing highlights.
        float ambientWeight = 1.-smoothstep(.22,.57,max(c.r,max(c.g,c.b)));
        c = lerp(c, c*float3(.73,.58,.76)+float3(.001,.002,.017),ambientWeight);
        if (material!=387) return c;
    }
    bool rail = p.z < -2824. && p.z > -7215. && abs(p.x-5570.) < 285.;
    bool service = p.z < -1698. && p.z > -2258. && p.x > 3370. && p.x < 5300.;
    if ((!rail && !service && !cistern) || p.y > 5. || p.y < -322.) return c;

    // Tunnel seams, seepage and the six authored lights (mesh_material.frag).
    if (rail) {
        float3 ambient = (float3(.62,.64,.66)+(1.-smoothstep(0.,435.,-p.z-2820.))*float3(.16,.18,.18))*float3(.64,.68,.73);
        float vertical=1.-smoothstep(.12,.78,abs(n.y));
        float lid=smoothstep(254.,277.,-p.y)*(1.-vertical);
        float2 wall=float2(abs(n.z)>.5?p.x:p.z,p.y);
        float2 chart=lerp(wall,p.xz,lid);
        float pore=stationNoise(chart*.29);
        float aggregate=stationNoise(chart*.064+8.)*.55+.45*stationNoise(chart*.018);
        float scaleAA=max(fwidth(chart.x),fwidth(chart.y));
        float2 panel=abs(frac((p.xz+float2(21.,69.))/float2(184.,126.))-.5)*float2(184.,126.);
        float joint=1.-smoothstep(.36,1.15+scaleAA,min(panel.x,panel.y));
        float stain=smoothstep(.33,.79,stationNoise(wall*float2(.062,.0034))*.68+.32*aggregate);
        float leak=stain*smoothstep(87.,272.,-p.y)*vertical;
        float tide=(1.-smoothstep(9.,48.+aggregate*30.,-p.y))*vertical;
        float textureWeight=1.-smoothstep(1.,6.,scaleAA);
        c*=1.+textureWeight*(pore-.5)*.22+(aggregate-.5)*.28;
        c*=lerp(float3(1.,1.,1.),float3(.54,.60,.53),min(1.,leak+.66*tide));
        c*=1.-lid*(joint*.51+.22*(1.-aggregate));
        if(lid>.1)c+=float3(.026,.033,.035)*aggregate*lid;
        ambient += fixtureWash(p,n,float3(5760,-234,-4840),235.)*float3(.23,.075,.035);
        ambient += fixtureWash(p,n,float3(5570,-242,-7080),365.)*float3(1.45,1.07,.64);
        float bays=fixtureWash(p,n,float3(5805,-211,-4470),250.) + fixtureWash(p,n,float3(5335,-211,-5160),250.)
                 + fixtureWash(p,n,float3(5805,-211,-6090),250.) + fixtureWash(p,n,float3(5335,-211,-6660),250.);
        // Preserve native shadow attenuation while tinting the room's existing fill.
        c *= ambient / float3(.41,.41,.41);
        c += paint*bays*float3(.39,.28,.15);
    }
    float run = -p.z;
    float3 light = run < 4815. ? float3(5800,-222,-4470) : run < 5625. ? float3(5340,-222,-5160)
               : run < 6375. ? float3(5800,-222,-6090) : float3(5340,-222,-6660);
    if (rail && run < 3950.) light = float3(5570,-285,-3370);
    if (rail && run > 6950.) light = float3(5570,-243,-7070);
    if (service) light = p.x > 4950. ? float3(5063,-213,-2230) :
                 p.x > 4510. ? float3(4851,-213,-1730) : p.x > 4100. ?
                 float3(4210,-222,-1730) : float3(3998,-215,-2225);
    float3 tone = rail ? float3(1.,.63,.32) : light.x == 4210. ? float3(.44,.8,.89) : float3(.99,.77,.52);
    float3 delta = p-light;
    if (rail) delta.z -= clamp(delta.z,-35.,35.);
    else delta.x -= clamp(delta.x,-42.,42.);
    float d2 = dot(delta,delta);
    float front = max(0.,dot(n,-delta)*rsqrt(d2+1.));
    float source = (.2+.8*front)*exp(-d2*.000017)+.73*exp(-d2*.00017);
    if (rail && p.x > 5650.) {
        float door = 1.-smoothstep(47.,190.,min(abs(p.z+4940.),abs(p.z+6550.))); c = lerp(c,max(c,paint*(.54+.09*front)),door*smoothstep(5650.,5760.,p.x)*smoothstep(-300.,-190.,p.y)*(1.-smoothstep(-95.,-12.,p.y)));
    }
    float luma = dot(c,float3(.26,.64,.10));
    c += tone * source * (.074+.87*luma);
    if ((rail || cistern) && material == 387) {
        float2 uv = float2((p.z+p.x)*.047, p.y*.09+(p.x-p.z)*.017);
        float oxide = stationNoise(uv)*.46 + stationNoise(uv*3.2+p.xx*.027)*.34 + stationNoise(uv*10.6)*.20;
        float pit = smoothstep(.53,.72,oxide);
        c *= lerp(float3(.58,.69,.70),float3(1.32,.69,.38),pit);
        float3 v = normalize(eye-p);
        float sheen = pow(max(0.,dot(reflect(-v,n),normalize(float3(.28,-1.,.37)))),18.);
        c += (.025+.14*source)*(1.-pit)*sheen*float3(.8,.92,.96);
        if (rail && p.y > -189. && p.y < -60. && p.x<5410.) {
            float stripe = 1.-smoothstep(4.,5.,abs((420.*frac((p.z+160.)/420.))-210.));
            c = lerp(c,c*float3(2.5,1.9,.65)+float3(.068,.042,.009),stripe*(1.-pit));
        }
    }
    if (rail && p.y > -1.5 && abs(n.y)>.78) {
        float2 q = p.xz;
        float moisture = stationNoise(q*.014)*.65+stationNoise(q*.043)*.26+stationNoise(q*.144)*.09;
        float pool = smoothstep(.48,.58,moisture+.12*smoothstep(110.,241.,abs(p.x-5570.)));
        float3 mirrorEye = p-eye;
        float2 hit = p.xz + (p.y-light.y)*mirrorEye.xz/max(mirrorEye.y,1.);
        float2 offset = hit-light.xz;
        offset.y -= clamp(offset.y,-35.,35.);
        float glint = exp(-dot(offset,offset)*.00024);
        float spill = exp(-dot(delta.xz,delta.xz)*.000034);
        c *= 1.-.29*pool;
        c += tone*(glint*.72+spill*.105)*(.12+.88*pool);
    }
    return c;
}

// All coordinates in centimetres, Y down. Positions from the authored
// double lantern fixtures and basin depressions in the continuous city.
static const float4 plazaPoles[6]={
    float4(-650,-260,0,30),float4(650,-260,0,30),
    float4(-522,-1040,0,30),float4(522,-1040,0,30),
    float4(-610,-1520,30,0),float4(630,-1520,30,0)
};
float plazaWeight(float2 p) {
    return (1.-smoothstep(900.,1340.,abs(p.x)))*(1.-smoothstep(1350.,1960.,abs(p.y+540.)));
}
float poolCoverage(float2 p) {
    const float4 basins[5]={float4(-65,-180,187,116),float4(175,-865,143,170),
        float4(-207,224,168,121),float4(485,-1094,114,172),float4(-415,552,111,233)};
    float coarse=stationNoise(p*.027);
    float edge=coarse*.30+stationNoise(p*.089)*.12-.10;
    float pool=0;
    [unroll]for(int i=0;i<5;i++){
        float2 off=(p-basins[i].xy)/basins[i].zw;
        pool=max(pool,1.-smoothstep(.55,.78,length(off)+edge));
    }
    float pockets=stationNoise(p*float2(.0062,.008))*.78+coarse*.22;
    return max(pool,smoothstep(.605,.702,pockets)*.94);
}
float vnHash(float2 p) {
    uint2 cell = uint2(int2(floor(p)));
    uint bits = (cell.x * 0x8da6b343u) ^ (cell.y * 0xd8163841u);
    bits ^= bits >> 13;
    bits *= 0x85ebca6bu;
    bits ^= bits >> 16;
    return float(bits & 0x00ffffffu) / 16777216.0;
}

float3 raindropRipple(float2 pos, float time, float seed) {
    float2 chart = pos / 57.0 + float2(seed, seed * .37);
    float2 cell = floor(chart);
    float id = vnHash(cell + float2(7, -13));
    float2 center = float2(.5,.5) + (float2(vnHash(cell+float2(4,2)),vnHash(cell-float2(3,9))) - .5) * .34;
    float2 radial = frac(chart) - center;
    float radius = length(radial);
    float age = frac(time * lerp(.52,.88,id) + id);
    float profile = radius - (.015 + age*.29);
    float ring = (1.0-smoothstep(.009,.026,abs(profile))) * (1.0-smoothstep(.12,.73,age));
    ring *= smoothstep(.0,.08,age);
    float slope = sin(profile*98.0)*ring*.23;
    return float3(radial * (slope/max(radius,.01)),ring);
}
float3 plazaLight(float3 p,float3 n,float3 view,float3 pigment,float day) {
    float3 light=0;
    float bulb=0;
    [loop]for(int i=0;i<6;i++){
        float4 rig=plazaPoles[i];
        float3 d=float3(rig.x,-299.,rig.y)-p;
        if(dot(d,d)>810.*810.)continue;
        [unroll]for(int side=-1;side<=1;side+=2){
            float3 delta=d+side*float3(rig.z,0.,rig.w);
            float r2=max(dot(delta,delta),1.);
            float3 L=delta*rsqrt(r2);
            float cutoff=1.-smoothstep(380.,780.,sqrt(r2));
            float flux=cutoff*cutoff/(1.+r2*.000012)*(.36+.64*smoothstep(-.32,.72,-L.y));
            float diffuse=saturate(dot(n,L));
            float bounce=smoothstep(.08,.9,-L.y)*(1.-abs(n.y));
            float edge=1.-saturate(dot(n,view));
            light+=flux*((.060+pigment*.96)*(.074+.926*diffuse+.21*bounce)+.145*edge*edge*smoothstep(-.2,.5,dot(n,L)));
            bulb=max(bulb,1.-smoothstep(11.,23.,sqrt(r2)));
        }
    }
    return (float3(1.54,.896,.384)*light/(1.+.79*light)*.79+float3(1.,.82,.67)*bulb*1.58)*(1.-smoothstep(.12,.82,day));
}
float3 plazaSurface(float3 color,float3 p,float3 normal,float3 v,float day) {
    float2 uv=p.xz*float2(.014,.009);
    float wet=smoothstep(.40,.71,stationNoise(uv)*.82+stationNoise(uv*2.7)*.18);
    float grazing=pow(1.-saturate(dot(normal,v)),3.);
    float hollows=stationNoise(uv*.37)*.66+wet*.34;
    float pool=max(poolCoverage(p.xz)*.89,.17*smoothstep(.24,.68,hollows)+.62*smoothstep(.485,.77,hollows));
    bool proxies=fx[29].x<0 && tree[3].w!=0;
    if(proxies)pool=max(pool,.11+.67*smoothstep(.17,.73,hollows));
    float rim=4.*pool*(1.-pool);
    color*=lerp(float3(.47,.50,.55),float3(.9,.91,.93),day)*(1.-.33*wet);
    color+=grazing*wet*lerp(float3(.028,.046,.062),float3(.077,.093,.101),day);
    color*=lerp(.86,1.14,stationNoise(p.xz*.0045))*(1.-.23*rim);
    if(pool<.01)return color;
    float time=mediaFrame/24.;
    float2 wind=sin(float2(dot(p.xz,float2(.092,.059))-time*2.1,dot(p.xz,float2(-.058,.116))+time*1.5));
    float detail=1.-smoothstep(340.,1250.,length(cameraEye()-p));
    float3 drops=raindropRipple(p.xz,time,0.);
    if(fx[29].w<=-2.)drops+=raindropRipple(p.xz,time,17.3);
    if(fx[29].w<=-3.)drops+=raindropRipple(p.zx,time,5.6).yxz;
    float2 slope=(wind*.005+drops.xy*.37*detail+clamp(normal.xz,-.4,.4)*(.017+.052*rim))*lerp(.86,.44,pool);
    float3 wn=unit(float3(slope.x,-1.,slope.y));
    float3 ray=reflect(-v,wn);
    float fresnel=.021+.979*pow(1.-saturate(dot(wn,v)),5.);
    float3 sky=lerp(float3(.24,.315,.39),float3(.51,.61,.73),day);
    float3 hit=sky;
    [branch] if(proxies)hit=reflectCity(p-float3(0,.8,0),ray);
    float2 dir=ray.xz/max(length(ray.xz),.001);
    float2 perp=float2(dir.y,-dir.x);
    float breakup=stationNoise(p.xz*float2(.055,.16));
    float sheen=0;
    [unroll] for(int k=0;k<6;k++){
        float4 pole=plazaPoles[k];
        float2 delta=pole.xy-p.xz;
        float along=dot(delta,dir);
        if(along>10. && along<2100.){
            float width=15.+along*.035;
            float blur=exp(-abs(296.+along*ray.y/max(length(ray.xz),.12))*.0041);
            float split=dot(pole.zw,perp);
            float2 lobe=(dot(delta,perp)+float2(split,-split)+(breakup-.5)*width*1.6)/width;
            sheen+=dot(exp(-lobe*lobe),float2(.5,.5))*blur*(1.-smoothstep(600.,2100.,along));
        }
    }
    float weight=proxies?.55+.27*grazing+.16*fresnel:.43+.53*fresnel;
    color=lerp(color,lerp(color*float3(.46,.56,.61),hit,weight),pool);
    return color+drops.z*detail*float3(.045,.055,.061)*smoothstep(.03,.30,pool)+float3(.91,.90,.88)*sheen*sqrt(pool)*(.27+.64*breakup)*(1.-.62*day)+hit*rim*.051;
}
float3 plazaScatter(float3 eye,float3 dir,float dist) {
    float3 result=0;
    [unroll]for(int j=0;j<6;j++){
        float4 pole=plazaPoles[j];
        [unroll]for(int s=-1;s<=1;s+=2){
            float2 loc=pole.xy+pole.zw*s;
            float3 relative=float3(loc.x,-296.,loc.y)-eye;
            float t=dot(relative,dir);
            float3 offset=relative-t*dir;
            float r2=dot(offset,offset);
            float strength=smoothstep(0.,100.,t)*(1.-smoothstep(1150.,2600.,t))*smoothstep(-110.,18.,dist-t);
            result+=float3(1.,.628,.407)*strength*(1.-.76*smoothstep(1100.,1570.,t))*(.075*exp(-r2*.000047)+.18*exp(-r2*.00041)+.41*exp(-r2*.0039));
        }
    }
    return result;
}

// First-person materials from the campaign bind pose. D3D screen Y is inverted.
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
float3 adrianHand(float2 uv,float3 n,float3 view,float3 world) {
    // The support tag is independent of UV winding. Bent digits retain both surfaces.
    uv.y=frac(uv.y);
    float2 p=float2((frac(uv.x)-.5)*256.,uv.y*320.-60.);
    float2 dx=ddx(p),dy=ddy(p);
    float det=dx.x*dy.y-dx.y*dy.x;
    float back=step(0.,-(uv.x<124.?1.:-1.)*det);
    float3 tx=ddx(world)*dy.y-ddy(world)*dx.y;
    tx*=sign(det)*rsqrt(max(dot(tx,tx),1.e-9));
    float3 ty=ddy(world)*dx.x-ddx(world)*dy.x;
    ty*=sign(det)*rsqrt(max(dot(ty,ty),1.e-9));
    float fine=vnNoise(p*1.82);
    float pore=vnNoise(p*.86+fine*.52);
    float fleck=vnNoise(p*.217);
    float flush=vnNoise(p*.054);
    float nail=0.,cuticle=0.,tip=0.,crease=0.,knuckle=0.,tendon=0.;
    float2 curve=float2(0.,0.);
    float moon=0., grainAlong=0., sidewall=0.;
    const float4 ends[5]={float4(-61.,184.,7.4,8.6),float4(-26.,197.,7.7,9.4),
        float4(6.,193.,7.2,9.6),float4(35.,172.,6.0,8.),float4(-79.,83.,8.3,9.)};
    const float2 bases[5]={float2(-42.,111.),float2(-15.,114.),float2(12.,109.),float2(34.,100.),float2(-47.,60.)};
    [unroll] for(int i=0;i<5;i++){
        float2 axis=normalize(ends[i].xy-bases[i]);
        float2 crossAxis=float2(axis.y,-axis.x);
        float2 diff=p-ends[i].xy;
        float2 q=float2(dot(diff,crossAxis),dot(diff,axis))/ends[i].zw;
        // Local millimetres around the distal phalanx. The crescent
        // is inset at the root, the free edge curves toward the sides.
        if (back>.5 && max(abs(q.x),abs(q.y))<1.38) {
            float2 a=q;
            a.x+=.048*a.y;
            a.x*=1.13-.055*a.y+.08*a.y*a.y;
            a.y=a.y*1.06+.048*a.x*a.x;
            float2 u=abs(a);
            float d=pow(dot(u*u,u),1./3.);
            float aa=clamp((length(dx)+length(dy))*.041,.053,.23);
            float plate=1.-smoothstep(.845-aa,.845+aa,d);
            float fold=1.-smoothstep(.014,.075+aa,abs(d-.891));
            float arc=a.y+.225*a.x*a.x;
            float ridge=vnNoise(float2(a.x*14.+a.y*.26,a.y*1.2))-.5;
            nail+=plate;
            tip+=plate*smoothstep(.635-aa,.68+aa,arc+.021*ridge);
            moon+=plate*(1.-smoothstep(-.52-aa,-.34+aa,a.y-.73*a.x*a.x))
                *(1.-smoothstep(.35,.67,u.x));
            sidewall+=plate*smoothstep(.44,.91,u.x);
            grainAlong+=plate*ridge*(1.-smoothstep(.09,.19,aa));
            cuticle+=fold*(.48+.52*(1.-smoothstep(.16,.74,a.y)));
            curve+=plate*((.23*a.x+.024*ridge)*crossAxis+.088*a.y*axis)
                -.046*fold*(a.x*crossAxis+a.y*axis);
        }
        float2 rel=p-bases[i];
        float len=length(ends[i].xy-bases[i]);
        float zone=exp(-q.x*q.x*.48);
        // A single arcing fold with a shallower companion on the palm.
        // Fade subpixel detail before it turns into a dark serrated stripe.
        float arc=dot(rel,axis)+1.12*min(q.x*q.x,1.8)+.28*(fleck-.5);
        float band=min(abs(arc-.445*len),min(abs(arc-.025*len),abs(arc-.755*len)));
        knuckle+=zone*exp(-band*band*.014);
        float soft=exp(-band*band*.53);
        float second=exp(-pow(abs(band-2.25),2.)*.92);
        crease+=zone*(soft+.21*(1.-back)*second)*(.60+.40*fine);
        tendon+=exp(-pow(abs(p.x-bases[i].x*(.51+.49*p.y/bases[i].y))*.23,2.))
               *smoothstep(16.,85.,p.y)*(1.-smoothstep(95.,125.,p.y));
    }
    float freckle=smoothstep(.83,.98,vnNoise(p*.37)*.78+pore*.22);
    float vein=p.x+11.*sin(p.y*.055)+5.*sin(p.y*.097)+2.*(fleck-.5);
    float vessels=exp(-vein*vein*.095)*(1.-smoothstep(69.,120.,p.y))*back;
    float3 pigment=float3(.823,.609,.493)*(.906+.125*flush+.061*fleck);
    pigment+=float3(.054,-.029,-.033)*knuckle;
    pigment+=float3(-.08,.015,.044)*vessels+float3(.05,.033,.012)*tendon*back;
    pigment*=1.-.139*crease-.13*freckle-.142*cuticle+.069*(pore-.5)+.040*(fine-.5);
    if (back<.5) {
        float pad=smoothstep(89.,156.,p.y);
        float palmLine=abs(p.y-83.+p.x*.34+.004*p.x*p.x+.73*fleck);
        pigment*=1.-.12*exp(-palmLine*palmLine*.21);
        pigment+=float3(.043,.009,.004)*pad;
    }
    // Warm translucent bed, pale keratin only on the free margin.
    float3 bed=float3(.87,.626,.582)+float3(.028,.042,.044)*(flush-.5);
    bed+=float3(.046,.095,.086)*moon+float3(.061,.158,.13)*tip;
    bed+=.036*grainAlong-.064*sidewall;
    pigment=lerp(pigment,bed,clamp(nail*.92,0.,1.));
    float2 textureSlope=float2(pore-.5,fine-.5)*.104*(1.-.87*nail);
    float2 bump=curve+textureSlope;
    n=normalize(n+tx*bump.x+ty*bump.y);
    float3 light=normalize(float3(-.46,-.86,.22)+view*.51);
    float incidence=saturate(dot(view,n));
    float daylight=saturate(fx[3].z);
    float wrap=clamp(.42+.58*dot(n,light),0.,1.);
    float shine=pow(max(0.,dot(n,normalize(light+view))),lerp(14.,34.,nail));
    float fresnel=pow(1.-incidence,2.7);
    float3 lit=pigment*float3(.87,.95,1.06)*(.275+.38*wrap+.15*incidence+.14*daylight);
    lit+=float3(.97,.94,.89)*shine*(.032+.103*nail)+float3(.073,.053,.045)*fresnel;
    return lerp(gradeScene(lit,0.),lit,.41);
}

float cottonDye(float2 uv) {
    float2 p=(uv-float2(.5,.08))*float2(260.,460./.72);
    float2 pixel=fwidth(p);
    float micro=1.-smoothstep(.52,1.65,max(pixel.x,pixel.y));
    float hem=p.y+2.8*sin(.042*p.x);
    float cuff=1.-smoothstep(32.,39.,hem);
    float seam=exp(-.15*(hem-35.)*(hem-35.));
    float rib=cos(2.12*p.x+sin(.11*p.y)*.46)*(1.-smoothstep(.72,2.65,pixel.x));
    float fuzz=vnNoise(.62*p)-.5;
    float grain=vnNoise(p*float2(1.45,.53))-.5;
    float fold=(.58*sin(.127*p.y+2.*sin(.031*p.x))+.42*sin(.095*p.y-.033*p.x));
    float bunch=(1.-cuff)*(.75*exp(-abs(p.y-59.)*.02)+.86*exp(-abs(p.y-218.)*.025));
    float yarn=sin(4.1*p.x+.73*p.y)+sin(3.92*p.y-.61*p.x);
    float dye=1.+micro*(.17*fuzz+.10*grain+.042*yarn)+.067*(vnNoise(.08*p)-.5);
    dye*=1.+cuff*(.135*rib-.14)-.23*seam+bunch*(.092*fold-.23*smoothstep(.24,1.,-fold));
    return dye;
}

// Instrument materials carry local coordinates, independent of atlas layout.
float3 vehicleInsert(float2 uv, int tag, float travel, float3 view) {
    if(tag<1213) {
        float3 sky=lerp(float3(.064,.093,.137),float3(.188,.231,.26),smoothstep(0.,.55,uv.y));
        float horizon=.39+.12*view.y;
        float road=1.-smoothstep(horizon-.04,horizon+.03,uv.y);
        sky=lerp(sky,float3(.049,.062,.073),road);
        return sky+.034*vnNoise(uv*float2(8.,5.)+travel*.00011);
    }
    float2 p=uv*2.-1.;
    int id=tag-1214;
    float r=length(p);
    float arc=frac((atan2(p.y,p.x)-2.35619449)/6.2831853)*1.3333333;
    float sector=frac(travel/8000.)*8000.;
    float speed=sqrt(.64+.0002*abs(sector-4000.));
    float reading=id==0?(.31*speed+.013*sin(travel*.008)):id==1?33.12*speed/140.:id==2?.66:.47;
    float angle=2.35619449+4.712389*reading;
    float2 axis=float2(cos(angle),sin(angle));
    float dist=length(p-axis*clamp(dot(axis,p),-.14,.79));
    float aa=clamp(fwidth(p.x)*.65,.012,.11);
    float ticks=id<2?32.:10.;
    float tick=abs(frac(arc*ticks+.5)-.5);
    float major=abs(frac(arc*ticks*.25+.5)-.5);
    float marks=(1.-smoothstep(.055,.055+aa*5.,tick))*smoothstep(.73,.78,r);
    marks=max(marks,(1.-smoothstep(.027,.027+aa,major))*smoothstep(.57,.63,r));
    marks*=step(arc,1.01)*(1.-smoothstep(.88,.93,r));
    float3 glow=(id==0 && arc>.78)?float3(1.,.22,.055):float3(.71,.89,.76);
    float3 c=float3(.019,.038,.042)+glow*(.085*r+.76*marks+.14*exp(-abs(r-.91)*31.));
    c+=float3(.055,.079,.104)*exp(-abs(p.y+.26-.22*p.x)*4.)*(1.-smoothstep(.76,.98,r));
    c+=float3(.19,.197,.199)*exp(-abs(r-.974)*51.);
    c+=float3(.94,.25,.08)*(1.-smoothstep(.012,.025+aa,dist));
    return lerp(c,float3(.19,.21,.21),1.-smoothstep(.07,.12,r));
}

float positiveMod(float a,float b){return frac(a/b)*b;}
// Driving profile carries actual elapsed milliseconds, independent of speed.
float cabinClock(){return mediaFrame*.001;}
// Time since each rubber edge last crossed this point on the tilted windshield.
// Inverse of the shared smoothstep linkage used by the two arms.

float wipeAge(float2 q,float time,float reach){
    float radius=length(q);
    float angle=atan2(q.y,-q.x+1.e-7);
    if(radius<6. || radius>reach || angle<0. || angle>1.31)return 9.;
    float progress=clamp(angle/radians(75.),0.,1.);
    float strokeTime=.8675*(.5-sin(asin(1.-2.*progress)/3.));
    return min(positiveMod(time-strokeTime,1.735),positiveMod(time+strokeTime,1.735));
}
float lastWipe(float2 p,float time){
    return min(wipeAge(float2(p.x-34.,33.05-p.y),time,63.6),
               wipeAge(float2(p.x-94.,36.35-p.y),time,61.8));
}
float3 rainOnGlass(float3 col,float2 p,float t,float scale,float flow,bool wiped){
    // Each drop has one birth, one meandering track and one wipe history.
    float2 grid=p*scale;
    float lane=floor(grid.x);
    float seed=vnHash(float2(lane,floor(scale*177.)));
    float rate=.56+seed*.55;
    float clock=t*rate+seed*12.;
    float cycle=floor(clock);
    float age=frac(clock);
    float drift=flow*(age*.26+age*age*.72);
    grid.y+=seed*7.-drift;
    float2 cell=floor(grid),v=frac(grid);
    float h=vnHash(cell+float2(cycle,scale));
    float2 centre=float2(.20+.60*vnHash(cell+8.3+cycle),.30+.48*vnHash(cell-13.5+cycle));
    float2 offset=v-centre;
    float2 head=p-offset/scale;
    float elapsed=age/rate;
    if(abs(offset.x)>.19 || offset.y>.33) return col;
    if(wiped){
    float since=lastWipe(head,t);
    if(since<elapsed || lastWipe(p,t)<.075) return col;
    }
    float mask=smoothstep(.0,.07,age)*(1.-smoothstep(.72,1.,age));
    offset.x+=flow*.026*sin(p.y*1.55+seed*77.);
    float size=(.029+.089*h*h)*(.62+.38*mask);
    float2 q=offset*float2(1.,1./(1.+.68*flow*age))/size;
    float r=length(q);
    float bead=(1.-smoothstep(.74,1.08,r))*mask;
    float trail=(1.-smoothstep(.004,.020,abs(offset.x)))*smoothstep(.005,.13,-offset.y)
                *(1.-smoothstep(.18,.63,-offset.y))*flow*mask*step(-offset.y,drift);
    float glint=exp(-13.*dot(q-float2(-.28,.43),q-float2(-.28,.43)));
    float rim=smoothstep(.50,.92,r)*(.45+.55*max(0.,-q.y));
    {
        float power=exp(-abs(frac((cameraEye().z+2750.)/3500.)-.5)*7.35);
        float3 tint=lerp(float3(.41,.59,.74),float3(1.,.66,.29),power);
        col+=tint*((.15+.65*power)*bead*(glint+rim*.36)+.095*trail);
    }
    return lerp(col,col*.40+float3(.011,.023,.039),bead*.88)
          +float3(.69,.83,.98)*(bead*(.018+.58*glint+.15*rim)+trail*.102);
}
float3 wetMirror(float3 col,float2 uv){
    // A side mirror spans few pixels. Keep the contact rim wider than a
    // sample and anchor it to the pane rather than the reflected scenery.
    float2 p=uv*float2(20.,15.);
    float t=cabinClock();
    float3 wet=rainOnGlass(col,p,t,.43,.08,false);
    wet=rainOnGlass(wet,p,t,.24,.74,false);
    return lerp(col,wet,1.28);
}
float driveRain(float2 uv,float time,float depth,float seed){
    float2 pos=uv*depth;
    pos.x-=.90*pos.y;
    pos.y-=time*(9.3+seed*.23);
    float2 cell=floor(pos);
    float id=vnHash(cell+seed);
    float2 delta=frac(pos)-float2(.16+.68*vnHash(cell+14.),.22+.56*vnHash(cell-5.));
    float width=clamp(fwidth(pos.x)*.54,.007,.18);
    float lengthY=.037+.098*id*id;
    float x=abs(delta.x+.32*(id-.5)*delta.y);
    float core=(1.-smoothstep(0.,width+.014,x))*.018/(width+.014);
    return core*(1.-smoothstep(.0,lengthY,abs(delta.y)))*smoothstep(.21,.96,id);
}


// Vehicle charts store distances in glass/panel space, independent of
// atlas packing. Sample the HDR sky along the wet coat's reflected ray,
// intersect a roadside strip and add the two nearest sodium fixtures.
float3 vehicleReflection(float3 p,float3 R,float gloss) {
    float sky=1.-smoothstep(-.27,.04,R.y);
    float side=R.x<0.?-1.:1.;
    float t=clamp((side*714.-p.x)/(side*max(.035,abs(R.x))),0.,5200.);
    float2 hit=float2(p.z+R.z*t,-p.y-R.y*t);
    float block=floor(hit.x/680.);
    float roof=245.+121.*vnHash(float2(block,side));
    float width=16.+(1.-gloss)*70.+t*.018;
    float wall=smoothstep(0.,width,hit.y)*(1.-smoothstep(roof-width,roof+width,hit.y));
    float window=(1.-smoothstep(.11,.28,abs(frac(hit.x/167.)-.5)))
        *(1.-smoothstep(35.,82.,abs(hit.y-146.)));
    float3 ambient=lerp(float3(.043,.056,.074),skyRadiance(R)*1.14+.046,sky);
    ambient=lerp(ambient,float3(.051,.074,.086)+window*float3(.107,.105,.092),wall*.84);
    float z=-1000.+round((p.z+1000.)/3500.)*3500.;
    [unroll]for(int k=0;k<2;k++){
        float3 d=float3(k==0?-545.:545.,-696.5,z)-p;
        float a=saturate(dot(unit(d),R));
        float power=1./(1.+dot(d,d)*.0000017);
        ambient+=float3(1.,.815,.55)*power*(.38*pow(a,19.)+1.16*pow(a,lerp(55.,245.,gloss)));
    }
    return ambient;
}

float3 carLens(float2 st,bool rear,float3 N,float3 V) {
    float2 uv=float2(st.x,(st.y-.02)/.96);
    float glint=exp(-abs(reflect(-V,N).y+.24)*15.);
    if(!rear){
        float u=uv.x<.4?(uv.x-.02)/.36:frac((uv.x-.41)/.13);
        float2 q=2.*float2(u,uv.y)-1.;
        float d=length(q);
        float iris=1.-smoothstep(.75,1.,d);
        float fluting=1.+.082*cos(52.*q.x)*(1.-smoothstep(.03,.16,fwidth(q.x)));
        float emitter=iris*(.40+.94*exp(-3.8*d*d)+.26*exp(-18.*abs(d-.65)));
        float3 tint=uv.x>.70?float3(1.,.51,.115):float3(1.,.952,.797);
        return tint*(.118+fluting*emitter)+.23*glint;
    }
    bool lit=uv.x>.50;
    float u=(uv.x-(lit?.52:.02))/.46;
    float v=uv.y;
    float amber=smoothstep(.74,.77,u);
    float white=(1.-smoothstep(.18,.21,u))*(1.-smoothstep(.48,.52,v));
    float center=u<.2?.099:u<.477?.338:u<.755?.616:.875;
    float2 q=(float2(u,v)-float2(center,.5))*float2(7.3,2.36);
    float2 cell=float2(u,v)*float2(33.,10.);
    float2 cut=cos(cell*6.28318)*(1.-smoothstep(.29,.92,fwidth(cell)));
    float facets=.98+.13*cut.x+.08*cut.y+.06*cut.x*cut.y;
    float3 tint=lerp(float3(.58,.019,.012),float3(.97,.31,.025),amber);
    tint=lerp(tint,float3(.68,.71,.73),white);
    float d=length(q);
    float3 col=tint*(.31+.17*smoothstep(-.85,.76,q.y)+.12*cos(16.*d));
    float fire=lit?(1.-amber)*smoothstep(.18,.22,u):0.;
    col+=fire*(float3(.91,.046,.014)*(.24+.99*exp(-2.72*d*d)+.21*exp(-abs(d-.66)*10.))
        +float3(.42,.16,.055)*exp(-15.*d*d));
    float seam=min(abs(u-.755),min(abs(u-.477),abs(u-.20)));
    float edge=max(abs(u-.5),abs(v-.5));
    col*=facets*(.46+.54*smoothstep(.002,.02,seam))*(1.-.72*smoothstep(.448,.5,edge));
    return col+float3(.60,.78,.89)*(.17*glint+.12*exp(-abs(v-.16)*47.));
}

float3 vehicleFinish(int id,float3 light,float3 base,float rough,float3 N,float3 V,float3 p,float2 st,inout float alpha){
    if(id==745 || id==746)return carLens(st,id==746,N,V);
    float cosine=saturate(abs(dot(N,V)));
    float rim=pow(1.-cosine,4.);
    if(id==742 || id==744 || id==748){
        float hub=id==742?0.:1.;
        return light*(.54+.48*hub)+(.023+.055*hub)+rim*(.024+.062*hub);
    }
    if(id==1574 || id==1566)return float3(.024,.031,.036)+.047*rim;
    float3 R=reflect(-V,N);
    if(id==743 || id==734 || id==738){
        // The cabin already has a single wiper-driven rain layer.
        if(id==734 || (id==743 && cameraEye().y> -155.)){
            alpha=id==734?.045:.028;
            return float3(.085,.122,.147);
        }
        float2 cm=(st-float2(.5,0.))*float2(320.,100.);
        float pixel=max(length(ddx(cm)),length(ddy(cm)));
        float3 incoming=vehicleReflection(p,R,.97);
        float3 glass=lerp(float3(.044,.078,.094),incoming,.71+.25*rim);
        if(id==743 && N.z>.55){
            float wire=abs(frac(cm.y/3.65)-.5);
            float heater=(1.-smoothstep(.01,.024+pixel*.13,wire))*(1.-smoothstep(.52,1.2,pixel));
            glass=lerp(glass,float3(.225,.124,.061),.47*heater);
        }
        alpha=.43+.17*(1.-cosine)+.31*rim;
        if(pixel<2.3 && weather.x>0.){
            float3 wet=rainOnGlass(glass,cm,cabinClock(),.31,.54,false);
            wet=rainOnGlass(wet,cm,cabinClock(),.60,.064,false);
            glass=lerp(glass,wet,weather.x*(1.-smoothstep(.62,2.3,pixel)));
        }
        return glass;
    }
    if(id==1575)return .04+.54*vehicleReflection(p,R,1.);
    if(id==749)return light*.71+.025+.095*rim;
    bool panel=id>=1560;
    float value=dot(base,float3(.26,.59,.15));
    float enamel=panel?1.:smoothstep(.012,.074,value)*(1.-.61*smoothstep(.55,.94,rough));
    float dirt=smoothstep(-63.,-14.,p.y);
    float coat=saturate(.29+.66*enamel-.25*dirt);
    float3 tint=panel?float3(.34,.364,.392):min(.53,base*.76+.035+enamel*float3(.206,.223,.24));
    float3 reflected=vehicleReflection(p,R,coat);
    float sky=saturate(-N.y);
    float3 color=light*(panel?.10:.47)+tint*(.199+.16*sky-.09*dirt);
    float weight=(.32+.51*rim+.18*(1.-cosine)+.075*sky)*coat;
    color=lerp(color,reflected,weight);
    color+=float3(.117,.137,.158)*exp(-abs(R.y+.19)*21.)*coat;
    if(id==1564 || id==1562){
        float x=abs(st.x-.5)*2.;
        float groove=1.-smoothstep(.013,.034,abs(st.y-.52));
        color*=1.-.56*groove;
        float2 lens=abs(float2(x-(id==1562?.518:.625),(st.y-(id==1562?.341:.628))*.32));
        float mask=(1.-smoothstep(.054,.068,lens.x))*(1.-smoothstep(.009,.016,lens.y));
        color=lerp(color,id==1562?float3(.44,.44,.385):float3(.47,.037,.019),mask);
    }
    return color;
}

// Paired projectors in vehicle space. Limit the cone vertically and
// longitudinally so a camera cut cannot move the light on the road.
float3 roadOptics(float3 p,float3 N,float3 V,float3 car){
    float3 q=p-car;
    float f=-q.z;
    float3 color=0.;
    if(f>0. && f<2050.){
        float width=27.+f*.178;
        float2 off=(q.x+float2(-57.,57.))/width;
        float2 lobes=exp(-off*off*1.25);
        float vertical=1.-smoothstep(.026,.14,-q.y/max(10.,f));
        float falloff=smoothstep(0.,58.,f)*(1.-smoothstep(510.,2050.,f));
        float cone=vertical*falloff*min(1.35,lobes.x+lobes.y);
        float incidence=saturate(dot(N,unit(-q))+.19);
        color+=float3(.45,.427,.34)*cone*(.37+.63*incidence);
    }
    if(abs(p.y)<9. && abs(N.y)>.78){
        float grain=.67+.33*wetNoise(p.xz*float2(.11,.029));
        float trail=abs(q.x)-58.;
        float rear=smoothstep(403.,465.,q.z)*(1.-smoothstep(473.,716.,q.z));
        float shape=trail/(13.+.089*max(0.,q.z-430.));
        color+=float3(.43,.023,.009)*rear*exp(-shape*shape)*grain;
        // Oncoming traffic, reflected along the observer's sight line.
        float3 other=float3(-142.,-61.,-10384.+cabinClock()*860.);
        float3 toLamp=other-p;
        if(toLamp.z<0. && toLamp.z> -1550.){
            float2 beam=(toLamp.x+float2(-62.,62.))/(21.-toLamp.z*.145);
            float2 pair=exp(-beam*beam);
            float aligned=pow(saturate(dot(unit(toLamp),reflect(-V,N))),48.);
            color+=float3(.66,.62,.49)*grain*(.13+.63*aligned)*(pair.x+pair.y)*smoothstep(-1550.,-260.,toLamp.z);
        }
    }
    return color;
}
float3 tripWeather(float3 col,float3 toEye){
    float dist=length(toEye);
    if(dist<112.) return col;
    float3 dir=-toEye/dist;
    bool cabin=cameraEye().y > -155.;
    float t=cabinClock();
    float2 screen=float2(atan2(dir.x,-dir.z)*5.4,dir.y);
    float streak=driveRain(screen,t,7.7,6.)+.75*driveRain(screen,t*1.12,13.8,14.);
    float mist=1.-exp(-max(0.,dist-107.)*.0032);
    col+=float3(.51,.63,.78)*streak*mist*(.45+.35*dot(col,float3(.24,.60,.16)));
    float veil=smoothstep(1500.,5400.,dist)*(1.-smoothstep(.04,.38,abs(dir.y)));
    col=lerp(col,float3(.154,.201,.242),.66*veil);
    if (!cabin) return col;
    float width=dir.x<0.?34.:99.;
    float2 side=dir.zy*width/max(.01,abs(dir.x)-.37*dir.y);
    if(side.x> -63. && side.x<48. && side.y> -18. && side.y<24.){
        side.x-=.32*side.y;
        col=rainOnGlass(col,side,t,.59,.07,false);
        return rainOnGlass(col,side,t,.23,1.43,false);
    }
    if(dir.z>-.04)return col;
    float2 p=dir.xy*60./max(.1,-dir.z-1.539865*dir.y);
    if(p.y>21. || p.y< -18. || p.x< -31. || p.x>95.)return col;
    float2 pane=p*float2(1.,1.83608);
    float wet=smoothstep(.06,1.2,lastWipe(pane,t));
    col=rainOnGlass(col,pane,t,.65,.06,true);
    col=rainOnGlass(col,pane,t,.235,1.60,true);
    col=rainOnGlass(col,pane,t,.128,1.89,true);
    return col+wet*float3(.013,.019,.024);
}

float4 fragMain(Varyings input):SV_Target {
    if(input.surface.y<=-2200. && input.surface.y>=-2212.) {
        int id=int(-input.surface.y)%10;
        clip(input.detail.z-12.);
        float2 st=input.detail.xy/max(input.detail.z,.001);
        clip(1.-abs(st));
        if(id!=0) {
            float u=input.detail.w*6.49*st.x, y=5.22*st.y;
            clip(float4(6.13-u,6.10+u-.10*y,4.98+y,4.43-y-.207*u));
            clip(float4(6.86-y-.78*u,8.37+y-.86*u,8.91+y+u,16.45-y+2.16*u));
        }
        float3 p=input.world;
        float lamp=pow(max(0.,cos(.003927*(p.z+1000.))),8.);
        float3 light=input.shade+float3(.15,.10,.05)*lamp*smoothstep(80.,420.,abs(p.x))*(1.-smoothstep(460.,990.,abs(p.x)));
        float3 glass=lerp(light,float3(.19,.23,.27),smoothstep(600.,5100.,input.detail.z));
        // Rain behind the vehicle belongs in all three projections. Only
        // exterior lenses accumulate beads on their own reflective surface.
        float2 lens=.5+.5*st;
        float2 film=lens*float2(id==0?2.9:1.35,1.);
        float time=cabinClock();
        float streak=driveRain(film,time*.76,6.8,11.+id)
                    +.62*driveRain(film,time*.91,10.4,21.+id);
        glass+=float3(.36,.49,.64)*streak*(.38+.48*smoothstep(45.,470.,input.detail.z));
        if(id!=0)glass=wetMirror(glass,lens);
        return float4(glass,1);
    }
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
    // Flat tiled surfaces retain continuous UVs through interpolation. Wrap
    // inside the chart only at sampling time, including the four filter taps.
    bool tiled=input.surface.y==-903.;
    float4 chart=input.detail;
    float2 spanUV=tiled?chart.zw-chart.xy:float2(1,1);
    float2 uv=tiled?chart.xy+frac(input.uv)*spanUV:input.uv;
    if(tiled)input.detail=0.;
    float4 t=atlas.SampleLevel(linearClamp,uv,0);
    // Filter minified charts without reading beyond the adjacent atlas tile.
    float2 du=ddx(input.uv)*spanUV, dv=ddy(input.uv)*spanUV;
    uint texW,texH;atlas.GetDimensions(texW,texH);
    float2 texSize=float2(texW,texH);
    float footprint=max(length(du*texSize),length(dv*texSize));
    if(fx[29].w<0 && footprint>1.1){
        float2 r=clamp((du+dv)*.27,-1.75/texSize,1.75/texSize);
        float2 s=clamp((du-dv)*.27,-1.75/texSize,1.75/texSize);
        float2 a=uv+r,b=uv-r,c=uv+s,d=uv-s;
        if(tiled){
            float2 inv=1./max(spanUV,1.e-8);
            a=chart.xy+frac(input.uv+r*inv)*spanUV;
            b=chart.xy+frac(input.uv-r*inv)*spanUV;
            c=chart.xy+frac(input.uv+s*inv)*spanUV;
            d=chart.xy+frac(input.uv-s*inv)*spanUV;
        }
        float4 filtered=(atlas.SampleLevel(linearClamp,a,0)+atlas.SampleLevel(linearClamp,b,0)
                        +atlas.SampleLevel(linearClamp,c,0)+atlas.SampleLevel(linearClamp,d,0))*.25;
        t=lerp(t,filtered,.88*smoothstep(1.1,2.2,footprint));
    }
    // Backlit panels display the authored UI, independently of room lighting.
    if(input.surface.y==-904.) return float4(t.rgb*input.shade.rgb,t.a*input.surface.x);
    bool hebe=input.surface.y==-333.;
    float alpha=(hebe?1.:t.a)*input.surface.x;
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
    if(input.surface.y<=-1210. && input.surface.y>=-1217. && fx[29].w<0)
        return float4(vehicleInsert(input.detail.zw,int(-input.surface.y),(220.-eye.z)/.92,v),alpha);
    if((input.surface.y==-123. || input.surface.y==-124.) && fx[29].w<0)
        return float4(adrianHand(input.detail.zw+float2(-input.surface.y,0.),n,v,input.world),alpha);
    int finish=(int)max(0.,-input.surface.y);
    bool vehicle=fx[28].z==3 && ((finish>=740 && finish<=749) || finish==734 || finish==738 || (finish>=1560 && finish<=1575));
    float3 shellNormal=n;
    float3 mr=1, emissive=0;
    float ao=1;
    float3 px=ddx(input.world),py=ddy(input.world);
    float2 u=ddx(input.detail.xy),w=ddy(input.detail.xy);
    float det=u.x*w.y-u.y*w.x;
    if(input.detail.x>0 && abs(det)>1e-14) {
        float3 normal=atlas.SampleLevel(linearClamp,input.detail.xy,0).xyz*2-1;
        if(vehicle)normal.xy*=finish==742?.74:.115;
        float3 axis=(px*w.y-py*u.y)*sign(det);
        float3 tangent=unit(axis-n*dot(n,axis));
        float3 bitangent=cross(n,tangent);
        if(dot(bitangent,(py*u.x-px*w.x)*sign(det))<0) bitangent=-bitangent;
        n=unit(tangent*normal.x+bitangent*normal.y+n*normal.z);
    }
    bool vehicleUV=vehicle && (finish==743 || finish==734 || finish==738 || finish>=1560);
    if(!vehicleUV && input.detail.z>0 && (input.surface.y>-745. || (vehicle && finish>=747 && finish<=749)) && input.surface.y!=-101. && input.surface.y!=-123. && input.surface.y!=-124. && (input.surface.y>-334. || input.surface.y<-337.)) mr=atlas.SampleLevel(linearClamp,input.detail.zw,0).rgb;
    if(!smoothMesh && input.extra.x>0) ao=atlas.SampleLevel(linearClamp,input.extra.xy,0).r;
    if(!smoothMesh && input.extra.z>0) emissive=atlas.SampleLevel(linearClamp,input.extra.zw,0).rgb;
    if (input.surface.y>0) {
        float span=max(fwidth(alpha),.05);
        alpha=saturate((alpha-input.surface.y)/span+.5);
        clip(alpha-.01);
    }
    if(input.surface.y==-101.) t.rgb*=cottonDye(input.detail.zw);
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
        if(storyRoom && fx[29].w < -8 && fx[29].w > -16) {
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
            // Zero diffuse and zero attenuation cannot contribute, including
            // specular here. Interior visibility still drives contact shading.
            [branch] if(a<=0 || (!storyRoom && room==0 && dot(n,L)<=0)) continue;
            if(i==0 && fx[29].x<0)
                a*=shadowMapPCF(input.world,dot(n,L),geomNormal);
            else if(a>.001 && (storyRoom || dot(geomNormal,L)>0) && (((uint)fx[29].y & (1u<<i))!=0u)) {
                // Double sided room receivers can face away from the light.
                // Offset on the light side before tracing back to the fixture.
                float3 origin=input.world+geomNormal*(room>0?(dot(geomNormal,L)<0?-.48:.48):.006);
                // A conditional expression lets FXC evaluate both walks. The
                // lamp type is uniform, so issue only the required traversal.
                float vis;
                [branch] if(pos.w>0) vis=roomVisibility(origin,pos.xyz-origin);
                else vis=visibility(origin,L,1e8);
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
    float plaza=fx[28].z==2 && fx[29].w<0 ? plazaWeight(input.world.xz):0.;
    if(plaza>0. && abs(input.world.y)<12 && geomNormal.y<-.72){
        color=lerp(color,plazaSurface(color,input.world,n,v,saturate(fx[3].z)),plaza);
    } else if(fx[28].z==2 && fx[29].x<0 && geomNormal.y<-.72 && abs(input.world.y)<12) {
        float2 uv=input.world.xz*float2(.014,.009);
        float noise=.67*wetNoise(uv)+.24*wetNoise(uv*2.24)+.09*wetNoise(uv*6);
        float mask=smoothstep(.54,.67,noise)*saturate(1-length(input.world-eye)/2600);
        [branch] if(mask>.01 && tree[3].w!=0) {
            float3 rd=reflect(-v,unit(lerp(float3(0,-1,0),n,.07)));
            float3 hit=reflectCity(input.world-float3(0,.8,0),rd);
            float grazing=1-saturate(v.y*-1);
            float amount=.55+.27*grazing+.16*pow(grazing,5);
            color=lerp(color,hit,mask*amount);
        }
    }
    if(fx[29].w<0) {
        if(fx[29].w < -16) {
            if(input.world.z< -620.) color=memoryLightPass(color,base,input.world,geomNormal,n,eye-input.world);
        }else if(fx[29].w < -8){
            color=apartmentLight(color,base,input.world,geomNormal,n,eye-input.world);
        }else if(fx[28].z==4) color*=1-interiorOcclusion(input.world,204777.);
        else if(fx[28].z==2) color=streetLampPass(color,base,input.world,geomNormal,n,eye-input.world,fx[3].z);
        else if(fx[28].z==3) {
            float3 p=input.world;
            float3 car=fx[4].xyz;
            float pool=exp(-abs(frac((p.z+2750.)/3500.)*3500.-1750.)*.0039);
            color=color*float3(.76,.84,.96)+base*float3(.095,.149,.213)*.46;
            if(vehicle){
                float3 panel=unit(lerp(shellNormal,n,.35));
                color=vehicleFinish(finish,color,base,mr.g*input.surface.z,panel,v,p,input.detail.zw,alpha);
            }else{
                if(abs(p.y)<10 && abs(geomNormal.y)>.72)
                    color+=float3(.18,.112,.046)*pool*(.42+.58*wetNoise(p.xz*float2(.08,.024)));
                color+=roadOptics(p,geomNormal,v,car);
            }
            color+=float3(.194,.115,.053)*pool*(1.-smoothstep(0.,570.,abs(abs(p.x)-458.)))*(1.-smoothstep(0.,410.,abs(p.y)));
        }
        // The street view sees the same service corridor through the open door.
        bool gallery=fx[28].z==2 && input.world.z < -1698. && input.world.z > -2258. &&
                     input.world.x > 3370. && input.world.x < 5300.;
        if(fx[28].z==4 || gallery) color=stationLight(color,base,input.world,geomNormal,eye,(int)max(0.,-input.surface.y));
        if(fx[28].z==4 && eye.x < -10000.) color=refugeLight(color,base,input.world,n,eye)*float3(1.18,.97,.92);
        if(plaza>0.)color+=plaza*plazaLight(input.world,n,v,base,fx[3].z);
        if(hebe){
            float grain=dot(t.rgb,float3(.2126,.7152,.0722));
            float oxidation=smoothstep(.33,.72,stationNoise(input.world.xz*.0255)*.43+stationNoise(float2(input.world.x*.18+input.world.z*.22,input.world.y*.026))*.34+(1.-grain)*.23);
            float3 bronze=float3(.52,.398,.264)*lerp((.70+.72*grain).xxx,float3(.39,.75,.66),oxidation*.8);
            float fill=saturate(.5-.5*n.y);
            color=lerp(color,bronze*(.067+.17*fill+.42*fx[3].z)+float3(.022,.035,.052)*saturate(n.y),.74);
            color+=float3(.061,.079,.099)*(.52+.48*fill)*(1.-saturate(fx[3].z));
        }
        // The closed shop has cold fluorescent spill even with the torch off.
        // Apply the wash to indirect light without tinting the torch highlight.
        if(fx[28].z==4 && fx[29].w>=-8 && eye.x>5300. && eye.x<6200. && eye.z>1800. && eye.z<2850.){
            float shade=1.-smoothstep(.16,.47,dot(color,float3(.21,.72,.07)));
            float ceiling=smoothstep(100.,295.,-input.world.y);
            float floorFill=1.-smoothstep(5.,140.,-input.world.y);
            float3 spill=lerp(float3(.060,.073,.086),float3(.006,.024,.054),ceiling);
            color=lerp(color,color*float3(.74,.83,1.)+spill+.027*floorFill,shade*(.69+.31*ceiling));
        }
        // Companion close-ups. Match the wrapped key in the project's
        // face_detail.glsl while retaining local shadow and eyelid motion.
        if(input.surface.y==-337.) {
            float closeUp=1.-smoothstep(140.,415.,length(eye-input.world));
            color=juneGarment(color,color,base,input.detail.zw*2048.,n,v,closeUp,clamp(color/max(base,.07),.015,1.25));
        }
        if(input.surface.y==-336.) {
            float2 st=input.detail.zw*2048.;
            float u=clamp((st.y-1715.)/123.,0.,1.);
            // Comb detail in the moving atlas. Bend the fine fibres slightly
            // relative to the guide and integrate them out at distance.
            float strand=st.x+.16*sin(14.*u+st.x*.22)+.09*sin(22.*u+st.x*.57);
            float footprint=fwidth(strand);
            float fine=1.-smoothstep(.18,.81,footprint);
            float resolved=1.-smoothstep(.82,3.3,footprint);
            float group=stationNoise(float2(strand*.45,1.6*u))-.5;
            float thread=stationNoise(float2(strand*3.8,2.5*u))-.5;
            float streak=clamp(.49+.39*group*resolved+.58*thread*fine
                             +.125*sin(strand*4.21)*resolved,.06,.96);
            float3 incidentColor=clamp(color/max(base,.07),.015,1.25);
            color=juneHairColor(v,streak,u,input.world,n,st,incidentColor);
        }
        if(input.surface.y==-334. || input.surface.y==-335.) {
            bool cornea=input.surface.y==-335.;
            float nearFace=1.-smoothstep(140.,415.,length(eye-input.world));
            float outdoors=fx[28].z==2 ? 1.-saturate(fx[3].z):0.;
            float3 soft=base*float3(.99,.925,.934);
            color=lerp(color,max(color,soft),nearFace*(.10+.90*outdoors));
            if(cornea) {
                color=juneCornea(color,base,input.detail.zw*2048.,n,v,nearFace);
            } else {
                float2 mm=(input.detail.zw-.5)*float2(214.,254.);
                float bounce=smoothstep(.012,.12,dot(max(color,0.),float3(.25,.61,.14)));
                float3 smoothN=dot(n,v)<0.?-n:n;
                color=juneSkinLight(color,mm,smoothN,v,bounce);
            }
        }
        // The reference city pass keeps the warm lamp return on June even
        // under the cold exterior grade. Fade it with distance and exposure.
        if(fx[28].z==2 && input.surface.y<=-334. && input.surface.y>=-337.) {
            float closeUp=1.-smoothstep(140.,415.,length(eye-input.world));
            float lamp=closeUp*(1.-saturate(fx[3].z));
            if(input.surface.y==-336.) {
                float shaft=smoothstep(.004,.062,dot(color,float3(.21,.72,.07)));
                color+=lamp*shaft*float3(.063,.028,.015);
            } else if(input.surface.y==-337.) {
                float leather=smoothstep(.032,.09,base.r-base.g);
                color*=1.+lamp*lerp(float3(.28,.21,.17),float3(.43,.077,.062),leather);
            } else if(input.surface.y==-334.) {
                color*=1.-lamp*float3(.035,.084,.095);
            }
        }
        bool closeSkin=input.surface.y==-334. && fx[28].z==2;
        color=gradeScene(color,closeSkin?.24:(fx[28].z==4 && eye.x>4070 && eye.x<4850?.36:1));

    }
#ifndef POST
    if(input.surface.y==-901. || input.surface.y==-902.) {
        bool water=input.surface.y==-901.;
        float3 N=geomNormal;
        float2 ripples=0.;
        float impact=0.;
        if(water){
            float2 st=input.world.xz;
            float phase=mediaFrame*.042;
            float3 rain=raindropRipple(st,phase,0.)+raindropRipple(st.yx,phase,5.6).yxz;
            impact=rain.z*(1.-smoothstep(550.,1500.,length(input.world-eye)));
            ripples=.004*float2(sin(dot(st,float2(.064,.037))+phase),cos(dot(st,float2(.033,-.12))-phase*1.2))+.071*rain.xy;
            N=unit(N+float3(ripples.x,0.,ripples.y));
        }
        float3 ray=reflect(-v,N);
        float3 reflection=lerp(float3(.11,.16,.2),float3(.36,.46,.55),saturate(-ray.y));
        if(fx[29].x<0 && fx[28].z==2 && water && tree[3].w!=0)
            reflection=reflectCity(input.world+N*.9,ray);
        if(environment.x>0. && !(fx[29].x<0 && fx[28].z==2 && water && tree[3].w!=0)) reflection=skyRadiance(ray);
        float facing=abs(dot(N,reflectPlane.xyz));
        if(facing>.90 && abs(dot(float4(input.world,1),reflectPlane))<5.){
            float4 point4=float4(input.world,1);
            float2 st=.5+.5*float2(dot(rows[0],point4),dot(rows[1],point4))/max(dot(rows[3],point4),.001)+ripples;
            float4 reflected=reflectionView.SampleLevel(linearClamp,st,0);
            reflection=lerp(reflection,reflected.rgb,saturate(reflected.a));
        }
        float fresnel=pow(1.-saturate(dot(v,N)),4.);
        color=lerp(color,reflection,water?.39+.48*fresnel:.94)+float3(.084,.124,.152)*impact;
    }
#endif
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
    return lerp(color,lerp(water,water,blood),weather.x*rain*exposure*(1.+.65*blood));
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
    // The memory and closed interiors have authored fog. Their world-space
    // coordinates can overlap the city, but they must never inherit its rain.
    if(fx[28].z==4) return color;
    float3 vWorld = cameraEye() - ray;
    // The side rooms are enclosed interiors outside the street grid.
    if (cameraEye().x < -10000.) return color;
    float2 eye = cameraEye().xz;
    float underground = max(serviceInterior(eye),
                            fogRoom(eye, float2(5265,-7220), float2(5875,-2820)));
    underground = max(underground, step(9300.,eye.x));
    // Limit the exposed segment at the gallery threshold. The indoor
    // part of this ray has neither rain nor the outdoor fog density.
    if(eye.x>5300. && eye.x<5900. && abs(eye.y+1978.)<280. && vWorld.x<5300. &&
       vWorld.x>3370. && abs(vWorld.z+1978.)<280. && !sky) {
        float entry=(eye.x-5300.)/max(1.,eye.x-vWorld.x);
        float3 door=lerp(cameraEye(),vWorld,entry);
        if(abs(door.z+1978.)<151. && door.y<5. && door.y> -305.)
            return cityRain(color,ray,length(ray),1.-smoothstep(145.,440.,length(ray)*entry));
    }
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
    float3 blueHour = lerp(float3(.251,.308,.359),float3(.087,.147,.207),zenith);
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
        blueHour += float3(.051,.062,.071)*scatter;
    }
    exteriorFog = lerp(exteriorFog,blueHour,nightAir);
    float3 halo = (0.).xxx;
    if (openAir > .01 && daylight < .99 && distance > 70.)
        halo = localMist(cameraEye(),direction,distance)*openAir*(1.-daylight)*lerp(.64,.16,square);
    if(nightAir>.001) halo+=plazaScatter(cameraEye(),direction,distance)*nightAir*.60;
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
    falloff += fairAir * (650. + 455.*zenith) + nightAir * (130. + 94.*zenith);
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
    falloff *= 1.+farLight*(.24+.18*aboveBank)*(1.-.84*nightAir);
    // Keep a layered skyline above the street fog. Ramp back to full
    // extinction before the streaming boundary so distant cells never pop.
    float skyline=clearAir*smoothstep(115.,410.,-vWorld.y)*smoothstep(540.,1550.,distance);
    falloff*=1.+.52*skyline;
    float depth = max(0.,distance - lerp(132.,230.,indoors))/falloff;
    float transmission = exp(-depth * depth * lerp(1.45,1.17,openAir));
    transmission *= 1.-openAir*smoothstep(2930.,3400.,distance);
    transmission *= 1.-bank * openAir * smoothstep(140.,610.,distance)*(.61-.12*nightAir-.135*farLight);
    color=lerp(color,dot(color,float3(.26,.65,.09)).xxx,openAir*(.058+(.34-.145*farLight)*smoothstep(146.,1020.,distance))*(1.-.42*fairAir-.43*nightAir));
    float ambient = lerp(lerp(.77 + .06*daylight, .81, indoors), .87, underground) + .042*nightAir;
    ambient = lerp(ambient, .91, hotelFrontage);
    float groundAir=nightAir*(1.-smoothstep(45.,390.,-vWorld.y));
    transmission*=1.-.04*groundAir*smoothstep(650.,1900.,distance);
    color*=lerp(1.,.88,nightAir*smoothstep(310.,990.,distance));
    float3 fogged = lerp(fogColor,color*lerp(1.,ambient,nearMask),transmission);
    if(nightAir>.001){
        // The six fixtures spill warmer light across the cobblestones
        // than across the raised benches and fountain.
        float nearFloor=1.-smoothstep(6.,38.,abs(vWorld.y));
        float warm=0.;
        [unroll]for(int j=0;j<6;j++){
            float2 q=vWorld.xz-plazaPoles[j].xy;
            warm+=exp(-dot(q,q)*.000025);
        }
        fogged+=nightAir*nearFloor*transmission*warm*float3(.328,.193,.104);
    }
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
// Follow the nearest lamp ray in the current depth buffer. Only receivers
// close to the pavement participate. Fade near the screen boundary and at
// the depth thickness limit so distant foreground objects do not cast.
float pavementShadow(float3 p,float2 size) {
    if(abs(p.y)>12. || plazaWeight(p.xz)<=0.) return 0.;
    float best=490.*490.;
    float2 lateral=0.;
    [unroll]for(int i=0;i<6;++i){
        float2 q=plazaPoles[i].xy-p.xz;
        float d=dot(q,q);
        if(d<best){best=d;lateral=q;}
    }
    float weight=(1.-smoothstep(260.,490.,sqrt(best)))*(1.-smoothstep(6.,12.,abs(p.y)));
    if(weight<=0.)return 0.;
    float3 stepRay=float3(lateral.x,-299.-p.y,lateral.y)*.027;
    float occluded=0.;
    [loop]for(int k=1;k<=12;++k){
        float4 q=float4(p+stepRay*k,1.);
        float w=dot(q,rows[3]);
        if(w<=fx[28].x)break;
        float2 uv=.5+.5*float2(dot(q,rows[0]),dot(q,rows[1]))/w;
        float2 edge=min(uv,1.-uv);
        if(any(edge<=0.))break;
        float gap=w-depthAt(uv,size);
        float hit=smoothstep(1.5,5.,gap)*(1.-smoothstep(24.,58.,gap));
        occluded=max(occluded,hit*saturate(min(edge.x,edge.y)*36.)*(1.-.035*k));
    }
    return occluded*weight;
}

// World-space ripple field shared by wet paving and glazed asphalt. Only
// march through screen depth for wet fragments, after opaque shading.
float3 wetGround(float3 rgb,float3 dir,float z,float2 size,bool trip){
    float3 eye=cameraEye();
    float3 p=eye+dir*z;
    if(abs(p.y)>9. || dir.y<.025 || z<108. || z>2540.)return rgb;
    if(trip && abs(p.x)>525.)return rgb;
    float time=trip?cabinClock():mediaFrame/24.;
    float2 uv=p.xz*float2(.014,.009);
    float hollows=stationNoise(uv*.37)*.66+.34*smoothstep(.40,.71,stationNoise(uv)*.82+stationNoise(uv*2.7)*.18);
    float wet=max(poolCoverage(p.xz),smoothstep(.48,.78,hollows));
    wet*=1.-smoothstep(1260.,2540.,z);
    if(wet<.035)return rgb;
    float3 rings=raindropRipple(p.xz,time,17.3)+raindropRipple(p.zx,time,5.6).yxz;
    float detail=1.-smoothstep(520.,1660.,z);
    float2 waves=rings.xy*.19*detail+float2(sin(p.z*.24+time*2.),sin(p.x*.34-time))*.005;
    float3 n=unit(float3(waves.x,-1.,waves.y));
    float3 ray=reflect(unit(dir),n);
    float3 reflected=float3(.129,.174,.212);
    float hit=0;
    float stride=max(z*.017,6.);
    float t=stride;
    [loop]for(int i=0;i<15;i++){
        float4 q=float4(p+ray*t,1.);
        float depth=dot(rows[3],q);
        if(depth<1.)break;
        float2 st=.5+.5*float2(dot(rows[0],q),dot(rows[1],q))/depth;
        if(any(st<.002)||any(st>.998))break;
        float gap=depth-depthAt(st,size);
        if(gap>0.){
            if(gap<stride*1.8+9.){
                reflected=sampleAt(st);
                hit=1.-smoothstep(850.,1960.,t);
            }
            break;
        }
        stride*=1.26;
        t+=stride;
    }
    float facing=1.-saturate(dot(-unit(dir),n));
    float strength=(.14+.56*hit)*wet*(.52+.48*facing);
    rgb=lerp(rgb,reflected,strength);
    return rgb+wet*detail*rings.z*float3(.083,.112,.132);
}

// Camera reprojection, sampled within the same depth layer. The first frame,
// camera cuts, cockpit geometry and the separately composited HUD stay sharp.
float3 lensBlur(float3 rgb,float2 uv,float3 world,float z,float2 size){
    float4 p=float4(world,1.);
    float w=dot(previousRows[3],p);
    if(w<=1. || z<150. || abs(w-z)>max(80.,.24*z))return rgb;
    float2 velocity=.5+.5*float2(dot(previousRows[0],p),dot(previousRows[1],p))/w-uv;
    float pixels=length(velocity*size);
    if(pixels<.6 || pixels>size.x*.13)return rgb;
    velocity*=min(environment.w,6./pixels);
    float3 sum=rgb;
    float weight=1.;
    [unroll]for(int k=1;k<=4;k++){
        float2 tap=uv+velocity*(k*.25);
        float coverage=1.-smoothstep(.02,.10,abs(depthAt(tap,size)-z)/max(z,1.));
        sum+=sampleAt(tap)*coverage;
        weight+=coverage;
    }
    return sum/weight;
}
float3 scatterMist(float3 rgb,float3 eye,float3 dir,float z,bool trip){
    float t=trip?cabinClock():mediaFrame/24.;
    float distanceCm=min(z*length(dir),4300.);
    if(distanceCm<160.)return rgb;
    float3 ray=unit(dir);
    float3 sky=skyRadiance(ray);
    float horizon=1.-smoothstep(.02,.44,abs(ray.y));
    if(environment.x>0) {
        float blend=trip?smoothstep(3800.,5600.,z)*.81:smoothstep(1450.,3150.,z)*(.76-.50*horizon);
        rgb=lerp(rgb,sky,blend);
    }
    float opacity=0.;
    float3 lighting=0.;
    float stepCm=(distanceCm-160.)/6.;
    [loop]for(int k=0;k<6;k++){
        float3 q=eye+ray*(160.+stepCm*(k+.5));
        float2 wind=q.xz*.0019+float2(-.039,.024)*t+q.y*float2(.0017,-.0021);
        float density=lerp(.43,stationNoise(wind),environment.y);
        float f=stepCm*.00020*smoothstep(.17,.83,density)*(1.-opacity);
        float beam=0.;
        if(trip){
            float dz=eye.z-q.z;
            float dx=abs(q.x-148.);
            beam=(1.-smoothstep(.09,.32,dx/max(dz,1.)))*smoothstep(170.,440.,dz)*(1.-smoothstep(540.,1610.,dz))*(1.-smoothstep(12.,170.,abs(q.y+53.)));
        }
        lighting+=f*(sky*.66+float3(.093,.126,.151)+float3(.56,.49,.32)*beam);
        opacity+=f;
    }
    return lerp(rgb,rgb*(1.-opacity)+lighting,environment.z);
}
float4 finish(Screen s):SV_Target {
    uint w,h;atlas.GetDimensions(w,h);
    float2 size=float2(w,h), px=1/size, uv=s.uv, delta=uv-.5;
    float4 a=fx[1], b=fx[2], c=fx[3];
    float3 rgb=sampleAt(uv);
    if(fx[28].z>=2)rgb=smoothEdge(uv,px,rgb);
    float z=depthAt(uv,size);
    if(environment.w>0. && z<fx[28].y*.985 && fx[28].z>0){
        float3 ax=rows[0].xyz,ay=rows[1].xyz;
        float3 dir=rows[3].xyz+2.*delta.x*ax/dot(ax,ax)+2.*delta.y*ay/dot(ay,ay);
        rgb=lensBlur(rgb,uv,cameraEye()+dir*z,z,size);
    }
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
    if(fx[28].z==3) {
        float3 ax=rows[0].xyz,ay=rows[1].xyz;
        float3 travelRay=rows[3].xyz+2.*delta.x*ax/dot(ax,ax)+2.*delta.y*ay/dot(ay,ay);
        if(qualityLevel()>=2)rgb=wetGround(rgb,travelRay,z,size,true);
        if(environment.z>0.)rgb=scatterMist(rgb,cameraEye(),travelRay,z,true);
        if(weather.x>0.)rgb=lerp(rgb,tripWeather(rgb,-travelRay*z),weather.x);
    }
    if(fx[29].w<0 && (fx[28].z==2 || fx[28].z==4)) {
        // Invert the same view planes as vertMain. Empty pixels and far
        // geometry share the same wind field and the same horizon radiance.
        float3 xAxis=rows[0].xyz, yAxis=rows[1].xyz;
        float3 dir=rows[3].xyz+2*delta.x*xAxis/dot(xAxis,xAxis)+2*delta.y*yAxis/dot(yAxis,yAxis);
        bool sky=z>fx[28].y*.995;
        rgb*=saturate(1-c.x*ao/16);
        c.x=0;
        if(!sky && fx[28].z==2 && qualityLevel()>=2)rgb=wetGround(rgb,dir,z,size,false);
        rgb=campaignVisibility(rgb,-dir*z,sky);
        if(!sky && fx[28].z==2 && qualityLevel()>=3 && fx[3].z<.82 && z<1800.)
            rgb*=1.-.46*(1.-smoothstep(.12,.82,fx[3].z))*pavementShadow(cameraEye()+dir*z,size);
        if(fx[28].z==2 && environment.z>0.)rgb=scatterMist(rgb,cameraEye(),dir,z,false);
        rgb=metered(rgb);
    }
    else if(fx[28].z==2 && z>fx[28].y*.995)
        rgb=float3(.29,.321,.348)*(.87+.19*smoothstep(-.16,.54,(uv.y-.5)*1.3));
    rgb=max(0,(rgb*saturate(1-c.x*ao/16)+a.x*bloom/16)*a.z);
    rgb=lerp(rgb,saturate((rgb*(2.51*rgb+.03))/(rgb*(2.43*rgb+.59)+.14)),a.w);
    rgb=lerp(dot(rgb,float3(.2126,.7152,.0722)).xxx,rgb,b.y);
    rgb=((rgb-.5)*b.z+.5)*(1-b.x*smoothstep(.04,.5,dot(delta,delta)));
    rgb*=1.+float3(.11,.014,-.12)*weather.y;
    if(weather.w>0.)rgb+=(vnHash(floor(uv*size)+float(mediaFrame%127))-.5)*weather.w;
    return float4(saturate(rgb),1);
}
#endif
