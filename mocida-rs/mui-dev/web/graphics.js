import {paintCanvas} from './painter.js';
import {backingDensity} from './touch.js';

const coarse=typeof matchMedia==='function'&&matchMedia('(pointer: coarse)').matches;

// Projection rows follow native/scene3d/scene.cpp, including the down-positive
// Y axis, near clipping and affine parallax in logical units.
function projection(scene,w,h) {
  const [x,y,z,yaw,pitch,fov,near,far]=scene.camera;
  const rad=Math.PI/180;
  const sy=Math.sin(yaw*rad), cy=Math.cos(yaw*rad);
  const sp=Math.sin(pitch*rad), cp=Math.cos(pitch*rad);
  const row=(a,b,c,d=0)=>[a,b,c,d-a*x-b*y-c*z];
  if (scene.parallax) {
    const v=2*scene.parallax, u=v*h/w, k=.35*cp-sp, d=.5/far;
    return new Float32Array([
      ...row(cy*u,0,sy*u), ...row(-sy*k*v,(cp+.35*sp)*v,cy*k*v),
      ...row(sy*cp*d,-sp*d,-cy*cp*d,.5), ...row(0,0,0,1)
    ]);
  }
  const fy=1/Math.tan(.5*fov*rad), fx=fy*h/w, q=far/(far-near);
  return new Float32Array([
    ...row(cy*fx,0,sy*fx), ...row(sy*sp*fy,cp*fy,-cy*sp*fy),
    ...row(sy*cp*q,-sp*q,-cy*cp*q,-near*q), ...row(sy*cp,-sp,-cy*cp)
  ]);
}

const common=`
@group(0) @binding(0) var<uniform> rows: array<vec4f,4>;
@group(0) @binding(1) var atlas: texture_2d<f32>;
@group(0) @binding(2) var linearClamp: sampler;
struct Out {
  @builtin(position) pos:vec4f,
  @location(0) shade:vec4f,
  @location(1) uv:vec2f
}
`;
const mesh=common+`
@vertex fn vert(@location(0) xyz:vec3f,@location(1) rgb:vec3f,@location(2) uv:vec2f)->Out {
  let p=vec4f(xyz,1);
  return Out(vec4f(dot(rows[0],p),-dot(rows[1],p),dot(rows[2],p),dot(rows[3],p)),vec4f(rgb,1),uv);
}
@fragment fn frag(i:Out)->@location(0) vec4f {
  var t=textureSample(atlas,linearClamp,i.uv).rgb;
  let weights=vec3f(.299,.587,.114);
  let photo=dot(t,weights)<.97;
  if photo {
    t=(t-.5)*1.22+.5;
    t=mix(vec3f(dot(t,weights)),t,1.08);
  }
  let lift=clamp(dot(i.shade.rgb,vec3f(.333))-.42,0.,.45);
  var c=(i.shade.rgb+vec3f(-.02,.01,.05)*lift)*t;
  if photo { c=(c-.5)*1.02+.5; }
  return vec4f(saturate(c),1);
}`;
const vector=common+`
@vertex fn vert(@location(0) xy:vec2f,@location(1) rgba:vec4f,@location(2) uv:vec2f)->Out {
  return Out(vec4f(xy*rows[0].xy+vec2f(-1,1),0,1),rgba,uv);
}
@fragment fn frag(i:Out)->@location(0) vec4f {
  let sampleColor=i.shade*textureSample(atlas,linearClamp,i.uv);
  return vec4f(sampleColor.rgb*sampleColor.a,sampleColor.a);
}`;

const effectsMesh=`
@group(0) @binding(0) var<uniform> rows: array<vec4f,4>;
@group(0) @binding(1) var atlas: texture_2d<f32>;
@group(0) @binding(2) var linearClamp: sampler;
@group(0) @binding(3) var<uniform> fx: array<vec4f,30>;
struct Out {
  @builtin(position) pos:vec4f,
  @location(0) shade:vec3f,
  @location(1) uv:vec2f,
  @location(2) world:vec3f,
  @location(3) surface:vec4f,
  @location(4) detail:vec4f,
  @location(5) extra:vec4f
}
@vertex fn vert(@location(0) xyz:vec3f,@location(1) rgb:vec3f,@location(2) uv:vec2f,@location(3) surface:vec4f,@location(4) detail:vec4f,@location(5) extra:vec4f)->Out {
  let p=vec4f(xyz,1);
  return Out(vec4f(dot(rows[0],p),-dot(rows[1],p),dot(rows[2],p),dot(rows[3],p)),rgb,uv,xyz,surface,detail,extra);
}
@group(0) @binding(4) var<storage,read> tree:array<vec4f>;
fn visibility(p:vec3f,L:vec3f,distanceLimit:f32)->f32 {
  let inv=1/select(L,vec3f(1e-7),abs(L)<vec3f(1e-8));
  var strength=1.;
  var k=0u;
  while k<u32(fx[29].x) {
    let a=tree[k]; let b=tree[k+1];
    if(a.w>0) {
      let first=(a.xyz-p)*inv; let last=(b.xyz-p)*inv;
      let lo=min(first,last); let hi=max(first,last);
      let entry=max(max(lo.x,lo.y),max(lo.z,0));
      let exitT=min(min(hi.x,hi.y),min(hi.z,distanceLimit));
      k=select(k+3,u32(a.w),entry>exitT);
      continue;
    }
    let edge=tree[k+2].xyz;
    k+=3;
    let h=cross(L,edge);
    let det=dot(b.xyz,h);
    if(abs(det)<1e-7){continue;}
    let diff=p-a.xyz;
    let u=dot(diff,h)/det;
    if(u<0 || u>1){continue;}
    let q=cross(diff,b.xyz);
    let v=dot(L,q)/det;
    let t=dot(edge,q)/det;
    if(v>=0 && u+v<=1 && t>.002 && t<distanceLimit) {
      strength*=1+a.w;
      if(strength<.01){return 0;}
    }
  }
  return strength;
}
fn unit(x:vec3f)->vec3f { return x*inverseSqrt(max(dot(x,x),1e-12)); }
@fragment fn frag(i:Out)->@location(0) vec4f {
  let t=textureSample(atlas,linearClamp,i.uv);
  var alpha=t.a*i.surface.x;
  var n=unit(cross(dpdx(i.world),dpdy(i.world)));
  let v=unit(fx[0].xyz-i.world);
  if(dot(n,v)<0){ n=-n; }
  var mr=vec3f(1); var ao=1.; var emissive=vec3f(0);
  let px=dpdx(i.world); let py=dpdy(i.world);
  let u=dpdx(i.detail.xy); let w=dpdy(i.detail.xy);
  let det=u.x*w.y-u.y*w.x;
  if(i.detail.x>0 && abs(det)>1e-14) {
    let normal=textureSampleLevel(atlas,linearClamp,i.detail.xy,0).xyz*2-1;
    let tangent=unit((px*w.y-py*u.y)*sign(det));
    let bitangent=unit((py*u.x-px*w.x)*sign(det));
    n=unit(tangent*normal.x+bitangent*normal.y+n*normal.z);
  }
  if(i.detail.z>0){mr=textureSampleLevel(atlas,linearClamp,i.detail.zw,0).rgb;}
  if(i.extra.x>0){ao=textureSampleLevel(atlas,linearClamp,i.extra.xy,0).r;}
  if(i.extra.z>0){emissive=textureSampleLevel(atlas,linearClamp,i.extra.zw,0).rgb;}
  if(i.surface.y>0) {
    if(alpha<i.surface.y){discard;}
    alpha=1;
  }
  let base=t.rgb*i.shade;
  var color=base;
  if(fx[0].w>0) {
    let r=i.surface.z*mr.g; let m=i.surface.w*mr.b;
    color=base*.18;
    for(var j=0;j<i32(fx[0].w);j++) {
      let pos=fx[4+3*j]; let lamp=fx[5+3*j]; let cone=fx[6+3*j];
      let ray=unit(cone.xyz);
      let d=pos.xyz-i.world;
      let L=select(-ray,unit(d),pos.w>0);
      var a=select(1.,saturate(1-length(d)/max(.001,pos.w)),pos.w>0);
      a=a*a;
      if(cone.w>0) {a*=smoothstep(cos(radians(cone.w)),cos(radians(.77*cone.w)),dot(-L,ray));}
      if(a>0 && (u32(fx[29].y)&(1u<<u32(j)))!=0u) {
        a*=visibility(i.world+n*.006,L,select(1e8,length(d),pos.w>0));
      }
      let spec=pow(saturate(dot(n,unit(v+L))),mix(120.,4.,r));
      let fresnel=mix(vec3f(.06),base,m);
      color+=lamp.rgb*lamp.a*a*saturate(dot(n,L))*(base*(1-.8*m)+spec*fresnel*(3-2*r));
    }
  }
  return vec4f(saturate(color*ao+emissive),alpha);
}`;

const effectsPost=`
@group(0) @binding(0) var<uniform> fx: array<vec4f,30>;
@group(0) @binding(1) var atlas: texture_2d<f32>;
@group(0) @binding(2) var linearClamp: sampler;
@group(0) @binding(3) var zbuffer: texture_depth_multisampled_2d;
struct Screen { @builtin(position) pos:vec4f, @location(0) uv:vec2f }
@vertex fn full(@builtin(vertex_index) id:u32)->Screen{
  let uv=vec2f(f32((id<<1u)&2u),f32(id&2u));
  return Screen(vec4f(uv*vec2f(2,-2)+vec2f(-1,1),0,1),uv);
}
fn depthAt(uv:vec2f,size:vec2f)->f32 {
  let z=textureLoad(zbuffer,vec2i(clamp(uv*size,vec2f(0),size-1)),0);
  let nearZ=fx[28].x; let farZ=fx[28].y;
  if (fx[28].z>0) {return nearZ/max(1-z*(1-nearZ/farZ),1e-7);}
  return max(.001,(z-.5)*2*farZ);
}
fn sampleAt(uv:vec2f)->vec3f {return textureSampleLevel(atlas,linearClamp,uv,0).rgb;}
@fragment fn finish(s:Screen)->@location(0) vec4f{
  let size=vec2f(textureDimensions(atlas)); let px=1/size;
  let uv=s.uv; let delta=uv-.5;
  let a=fx[1]; let b=fx[2]; let c=fx[3];
  var rgb=sampleAt(uv); let z=depthAt(uv,size);
  let blur=c.w*saturate(abs(z-c.z)/max(z,1));
  var bloom=vec3f(0); var sum=rgb;
  var ao=0.; var weight=1.;
  for(var j=0;j<16;j++) {
    let angle=f32(j)*2.399963;
    let dir=vec2f(cos(angle),sin(angle))*sqrt((f32(j)+.5)/16.)*px;
    if(a.x>0){bloom+=max(sampleAt(uv+dir*12)-a.y,vec3f(0));}
    if(c.x>0){
      let dz=(z-depthAt(uv+dir*9,size))/max(z,1);
      ao+=smoothstep(.002,.035,dz)*(1-smoothstep(.08,.36,dz));
    }
    if(blur>.2){
      let q=uv+dir*blur;
      let wt=step(z*.96,depthAt(q,size));
      sum+=sampleAt(q)*wt;
      weight+=wt;
    }
  }
  rgb=sum/weight;
  if(c.y>0 && z<fx[28].y*.95) {
    let slope=vec2f(depthAt(uv+vec2f(px.x,0),size)-z,depthAt(uv+vec2f(0,px.y),size)-z)/max(z,1);
    let n=normalize(vec3f(slope*size,-1));
    let ray=reflect(normalize(vec3f(delta,1)),n);
    for(var k=1;k<=24;k++){
      let t=f32(k)*.028;
      let q=uv+ray.xy*t;
      if(any(q<vec2f(0))||any(q>vec2f(1))){break;}
      let gap=z*(1+ray.z*t)-depthAt(q,size);
      if(gap>0 && gap<.045*z){
        rgb=mix(rgb,sampleAt(q),c.y*(1-abs(n.z))*(1-t));
        break;
      }
    }
  }
  if(b.w>0){
    let shift=delta*px*b.w;
    let base=sampleAt(uv);
    rgb+=vec3f(sampleAt(uv+shift).r-base.r,0,sampleAt(uv-shift).b-base.b);
  }
  rgb=max(vec3f(0),(rgb*saturate(1-c.x*ao/16)+a.x*bloom/16)*a.z);
  rgb=mix(rgb,saturate((rgb*(2.51*rgb+.03))/(rgb*(2.43*rgb+.59)+.14)),a.w);
  rgb=mix(vec3f(dot(rgb,vec3f(.2126,.7152,.0722))),rgb,b.y);
  rgb=((rgb-.5)*b.z+.5)*(1-b.x*smoothstep(.04,.5,dot(delta,delta)));
  rgb=saturate(rgb);
  // Transparent scenes keep their coverage, and bloom spilling past the
  // meshes adds its own, in premultiplied form.
  let coverage=textureSampleLevel(atlas,linearClamp,uv,0).a;
  if(coverage<1){
    let glow=saturate(a.x*bloom/16*a.z);
    let alpha=max(coverage,max(glow.r,max(glow.g,glow.b)));
    return vec4f(min(rgb,vec3f(alpha)),alpha);
  }
  return vec4f(rgb,1);
}`;

async function pipeline(device, format, scene, custom={}, transparent=false) {
  const fx=!!custom.effects;
  const builtIn=fx&&!custom.vertexShader&&!custom.fragmentShader;
  const stream={arrayStride:48,attributes:[0,1,2].map(i=>({shaderLocation:i+3,offset:i*16,format:'float32x4'}))};
  const module=device.createShaderModule({code:builtIn?effectsMesh:scene?mesh:vector});
  const over={srcFactor:'one',dstFactor:'one-minus-src-alpha'};
  return device.createRenderPipelineAsync({
    layout:device.createPipelineLayout({bindGroupLayouts:[device.createBindGroupLayout({entries:[
      {binding:0,visibility:GPUShaderStage.VERTEX|GPUShaderStage.FRAGMENT,buffer:{type:'uniform'}},
      {binding:1,visibility:GPUShaderStage.FRAGMENT,texture:{}},
      {binding:2,visibility:GPUShaderStage.FRAGMENT,sampler:{}},
      ...(fx?[{binding:3,visibility:GPUShaderStage.FRAGMENT,buffer:{type:'uniform'}},
        {binding:4,visibility:GPUShaderStage.FRAGMENT,buffer:{type:'read-only-storage'}}]:[])
    ]})]}),multisample:{count:4},
    vertex:{module:custom.vertexShader?device.createShaderModule({code:custom.vertexShader}):module,entryPoint:'vert',buffers:[{arrayStride:32,attributes:[
      {shaderLocation:0,offset:0,format:scene?'float32x3':'float32x2'},
      {shaderLocation:1,offset:scene?12:8,format:scene?'float32x3':'float32x4'},
      {shaderLocation:2,offset:24,format:'float32x2'}
    ]},...(fx?[stream]:[])]},
    depthStencil:scene?{format:'depth32float',depthWriteEnabled:!transparent,depthCompare:'less-equal'}:undefined,
    fragment:{module:custom.fragmentShader?device.createShaderModule({code:custom.fragmentShader}):module,entryPoint:'frag',targets:[{format,blend:transparent?{color:{...over,srcFactor:'src-alpha'},alpha:over}:scene?undefined:{color:over,alpha:over}}]}
  });
}

// Blends a premultiplied scene over the composed frame.
async function overlayPipeline({device,format}) {
  const module=device.createShaderModule({code:`
@group(0) @binding(0) var<uniform> place: array<vec4f,2>;
@group(0) @binding(1) var image: texture_2d<f32>;
@group(0) @binding(2) var linearClamp: sampler;
struct Out { @builtin(position) pos:vec4f, @location(0) uv:vec2f }
@vertex fn vert(@builtin(vertex_index) id:u32)->Out {
  let corners=array<vec2f,6>(vec2f(0,0),vec2f(1,0),vec2f(0,1),vec2f(0,1),vec2f(1,0),vec2f(1,1));
  let uv=corners[id];
  return Out(vec4f(place[0].xy+uv*place[0].zw,0,1),uv);
}
@fragment fn frag(i:Out)->@location(0) vec4f {
  return textureSampleLevel(image,linearClamp,i.uv,0)*place[1].x;
}`});
  const over={srcFactor:'one',dstFactor:'one-minus-src-alpha'};
  return device.createRenderPipelineAsync({layout:'auto',
    vertex:{module,entryPoint:'vert'},
    fragment:{module,entryPoint:'frag',targets:[{format,blend:{color:over,alpha:over}}]}});
}

// Shared composition tiles are BGRA in the WASM heap. Consume them before
// calling the runtime again so memory growth cannot detach a pending upload.
function compositionTile(module,frame,node) {
  const {width:w,height:h,pixels}=frame;
  const bytes=module.HEAPU8.subarray(pixels,pixels+w*h*4);
  // The frame may hold several backing pixels per logical pixel.
  const vertex=(u,v)=>[u*node.w,v*node.h,1,1,1,1,u,v];
  const data=new Float32Array([0,1,2,0,2,3].flatMap(i=>vertex(+(i===1||i===2),+(i>1))));
  return {data,batches:[{first:0,count:6,clip:[0,0,node.w,node.h]}],
    glyphs:{width:w,height:h,data:bytes,frame:true}};
}

// Copies BGRA pixels of one area into RGBA, a whole pixel at a time.
export function swizzle(src,dst,width,x,y,w,h) {
  for (let j=y;j<y+h;j++) {
    for (let i=j*width+x,end=i+w;i<end;i++) {
      const p=src[i];
      dst[i]=(p&0xff00ff00)|((p&0xff)<<16)|((p>>>16)&0xff);
    }
  }
}

// Moves the pixels of an area down by dy.
export function shiftPixels(buf,width,x,y,w,h,dy) {
  const step=Math.abs(dy);
  if (step>=h) return;
  const from=(dy<0?y+step:y)*width+x, to=(dy<0?y:y+step)*width+x, rows=h-step;
  if (w===width) { buf.copyWithin(to,from,from+rows*width); return; }
  for (let k=0;k<rows;k++) {
    const at=(dy<0?k:rows-1-k)*width;
    buf.copyWithin(to+at,from+at,from+at+w);
  }
}

// Without WebGPU a 2D canvas keeps the last frame. Scrolled content moves in a
// copy held here, and only the areas painted since then are converted.
export function createTilePresenter(heap,el,makeImage=(w,h)=>new ImageData(w,h)) {
  let image,dst,ctx,kept;
  return {destroy(){}, draw(node) {
    const frame=node.canvas.frame, {width:w,height:h,tick}=frame;
    let whole=!frame.dirty||tick!==kept+1;
    if (!image||image.width!==w||image.height!==h||el.width!==w||el.height!==h) {
      el.width=w; el.height=h;
      ctx=el.getContext('2d');
      image=makeImage(w,h);
      dst=new Uint32Array(image.data.buffer,image.data.byteOffset,w*h);
      whole=true;
    } else if (tick===kept) return;
    kept=tick;
    const src=new Uint32Array(heap(),frame.pixels,w*h);
    if (whole) {
      swizzle(src,dst,w,0,0,w,h);
      ctx.putImageData(image,0,0);
      return;
    }
    const clip=([x,y,u,v])=>{
      const x0=Math.max(0,x), y0=Math.max(0,y);
      return [x0,y0,Math.min(w,x+u)-x0,Math.min(h,y+v)-y0];
    };
    let moved=null;
    if (frame.shift) {
      moved=clip(frame.shift);
      if (moved[2]>0&&moved[3]>0) shiftPixels(dst,w,...moved,frame.shift[4]);
      else moved=null;
    }
    for (const area of frame.dirty) {
      const [x,y,u,v]=clip(area);
      if (u<=0||v<=0) continue;
      swizzle(src,dst,w,x,y,u,v);
      if (moved&&x>=moved[0]&&y>=moved[1]&&x+u<=moved[0]+moved[2]&&y+v<=moved[1]+moved[3]) continue;
      ctx.putImageData(image,0,0,x,y,u,v);
    }
    if (moved) ctx.putImageData(image,0,0,...moved);
  }};
}

// Pipelines of one device compile once, side by side.
const compiled=new WeakMap();
function once(gpu,key,build) {
  let held=compiled.get(gpu.device);
  if (!held) compiled.set(gpu.device,held=new Map());
  let made=held.get(key);
  if (!made) {
    held.set(key,made=Promise.resolve().then(build));
    made.catch(()=>held.delete(key));
  }
  return made;
}
const plainPipe=(gpu,scene)=>once(gpu,scene?'mesh':'vector',()=>pipeline(gpu.device,gpu.format,scene));
const overlayOf=gpu=>once(gpu,'overlay',()=>overlayPipeline(gpu));
function postPipe(gpu,code) {
  const {device,format}=gpu;
  const shared=once(gpu,'post',()=>({
    module:device.createShaderModule({code:effectsPost}),
    layout:device.createPipelineLayout({bindGroupLayouts:[device.createBindGroupLayout({entries:[
      {binding:0,visibility:GPUShaderStage.FRAGMENT,buffer:{type:'uniform'}},
      {binding:1,visibility:GPUShaderStage.FRAGMENT,texture:{}},
      {binding:2,visibility:GPUShaderStage.FRAGMENT,sampler:{}},
      {binding:3,visibility:GPUShaderStage.FRAGMENT,texture:{sampleType:'depth',multisampled:true}}
    ]})]})
  }));
  return once(gpu,'post:'+(code||''),async()=>{
    const {module,layout}=await shared;
    const fragment=code?device.createShaderModule({code}):module;
    return device.createRenderPipelineAsync({layout,
      vertex:{module,entryPoint:'full'},
      fragment:{module:fragment,entryPoint:'finish',targets:[{format}]}});
  });
}
const litPipe=(gpu,scene,transparent)=>once(gpu,JSON.stringify(['lit',transparent,scene.vertexShader||'',scene.fragmentShader||'']),
  ()=>pipeline(gpu.device,gpu.format,true,scene,transparent));

// Starts compiling what a composed page with embedded lit scenes will need.
// `passes` lists the sources of custom PostProcess fragments.
export function warmGraphics(gpu,{scenes=false,passes=[]}={}) {
  const work=[plainPipe(gpu,false)];
  if (scenes) {
    const lit={effects:true};
    work.push(litPipe(gpu,lit,false),litPipe(gpu,lit,true),postPipe(gpu,''),overlayOf(gpu),...passes.map(code=>postPipe(gpu,code)));
  }
  return Promise.allSettled(work);
}

// Each viewport has its own WebGPU presentation context, all on one device.
// Animated meshes expose a revision and fresh WASM slices for each pose.
// With `later`, embedded scenes join after the first frame; `later(error)` hears of a failure.
export async function createGraphics(gpu,module,nodes,elements,painters,invalidate,layers=[],publish,later=null) {
  const surfaces=new Map();
  const types=[...new Set(nodes.filter(c=>c.scene||c.canvas).map(c=>!!c.scene))];
  if ((layers.length||types.includes(true))&&!gpu) throw Error('A cena 3D precisa de um dispositivo WebGPU ativo.');
  const pipes=new Map();
  if (gpu) await Promise.all(types.map(async scene=>pipes.set(scene,await plainPipe(gpu,scene))));
  const custom=async scene=>{
    if (!scene?.effects) return scene?.vertexShader||scene?.fragmentShader
      ? pipeline(gpu.device,gpu.format,true,scene) : pipes.get(!!scene);
    const [solid,blend,post]=await Promise.all([
      litPipe(gpu,scene,false),
      litPipe(gpu,scene,true),
      scene.effects.post?Promise.all(scene.effects.passes.map(stage=>postPipe(gpu,stage.fragment))):undefined,
    ]);
    return {solid,blend,post};
  };
  const nodePipes=gpu?await Promise.all(nodes.map(c=>custom(c.scene))):[];
  const embedded=[];
  let disposed=false,busy=false,latest,seen=null;
  for (const layer of layers) {
    const id=layer.canvas?.id;
    if (id&&(!Object.hasOwn(painters,id)||typeof painters[id]!=='function'))
      throw Error('Canvas sem painter registrado: '+id);
  }
  const layerPipes=Promise.all(layers.map(async layer=>await custom(layer.scene)||await plainPipe(gpu,true)));
  // Surfaces read the heap as it is now, so late ones take the newest pose.
  const embed=(built,now)=>now.forEach((layer,i)=>{
    const id=layers[i].canvas?.id;
    const paint=(node,signals)=>paintCanvas(node,painters[id],signals,invalidate,null);
    embedded.push(surface(gpu,module,{},layer.scene,built[i],paint,true));
  });
  const deferred=!!later&&layers.length>0&&layers.every(l=>l.scene);
  if (deferred) layerPipes.catch(()=>{});
  else embed(await layerPipes,layers);
  // Never retain WASM typed arrays across an asynchronous GPU readback.
  // If input/resize arrived while mapping, render its newer snapshot next.
  async function compose(model) {
    latest=model;
    if (busy||disposed) return;
    busy=true;
    try {
      while (latest&&!disposed) {
        const current=latest;
        latest=null;
        const images=await Promise.all(embedded.map((s,i)=>current.layers[i].w&&current.layers[i].h&&!current.layers[i].above?s.draw(current.layers[i],current.signals):null));
        if (disposed) return;
        let changed=false;
        images.forEach((bytes,i)=>{
          if (!bytes) return;
          const dst=(latest||current).layers[i], src=current.layers[i];
          if (dst.w!==src.w||dst.h!==src.h||dst.above) { embedded[i].forget?.(); return; }
          module.HEAPU8.set(bytes,dst.target);
          changed=true;
        });
        if (changed) publish();
      }
    } finally {busy=false;}
  }
  // Custom Canvas painters can append a depth-tested mesh after the
  // vector batches. Keep the same transparent, multisampled color target.
  const canvasLayers = await Promise.all(nodes.map(c=>{
    const id=c.canvas?.id;
    return gpu && id && Object.hasOwn(painters,id)
      ? painters[id].createLayer?.(gpu) : null;
  }));
  nodes.forEach((c,i)=>{
    if (!c.scene&&!c.canvas) return;
    const id=c.canvas?.id;
    const painter=id&&Object.hasOwn(painters,id)?painters[id]:null;
    if (id&&typeof painter!=='function') throw Error('Canvas sem painter registrado: '+id);
    const el=elements[i];
    el.dataset.renderer=gpu?'webgpu':'2d';
    if (!gpu&&c.canvas?.frame) { surfaces.set(i,createTilePresenter(()=>module.HEAPU8.buffer,el)); return; }
    const paint=(node,signals)=>node.canvas?.frame
      ? compositionTile(module,node.canvas.frame,node)
      : paintCanvas(node,painter,signals,invalidate,gpu?null:el);
    surfaces.set(i,gpu?surface(gpu,module,el,c.scene,nodePipes[i],paint,false,canvasLayers[i]):{draw:paint,destroy(){}});
  });
  // Scenes that nothing covers are blended over the backing by the GPU.
  const backingAt=nodes.findIndex(c=>c.canvas?.frame);
  const backing=surfaces.get(backingAt);
  if (backing&&embedded.length) backing.overlay=await overlayOf(gpu);
  if (deferred) Promise.all([layerPipes,backing?overlayOf(gpu):null]).then(([built,overlay])=>{
    if (disposed) return;
    embed(built,seen?seen.layers:layers);
    if (backing) backing.overlay=overlay;
    if (seen) { invalidate(); }
  }).catch(error=>{ if (!disposed) later(error); });
  let lifted=[];
  // Scenes on a sheet that the browser scrolls get a canvas of their own there.
  const riders=[];
  let seat=null;
  function ride(s,i,layer) {
    let r=riders[i];
    if (!layer.ride||!layer.above||!seat) {
      if (r?.el.parentNode) r.el.remove();
      if (r) r.stale=true;
      return;
    }
    if (!r) {
      const el=document.createElement('canvas');
      el.setAttribute('aria-hidden','true');
      const ctx=el.getContext('webgpu');
      ctx.configure({device:gpu.device,format:gpu.format,alphaMode:'premultiplied',usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_DST});
      r=riders[i]={el,ctx,stale:true,at:''};
    }
    const [x,y,w,h,cx,cy,cw,ch,opacity]=layer.above;
    const at=layer.above.join();
    if (at!==r.at) {
      r.at=at;
      const cut=[cy-y,x+w-cx-cw,y+h-cy-ch,cx-x].map(v=>Math.max(0,v));
      Object.assign(r.el.style,{transform:`translate(${x}px,${y}px)`,width:w+'px',height:h+'px',opacity:String(opacity),
        clipPath:cut.some(v=>v>0.5)?`inset(${cut.map(v=>v+'px').join(' ')})`:'none'});
    }
    if (r.el.parentNode!==seat) { seat.append(r.el); r.stale=true; }
    const fresh=s.present(layer);
    if (!fresh&&!r.stale) return;
    r.stale=false;
    const image=s.output();
    if (r.el.width!==image.width||r.el.height!==image.height) { r.el.width=image.width; r.el.height=image.height; }
    const encoder=gpu.device.createCommandEncoder();
    encoder.copyTextureToTexture({texture:image},{texture:r.ctx.getCurrentTexture()},[image.width,image.height]);
    gpu.device.queue.submit([encoder.finish()]);
  }
  function lift(model) {
    const next=[];
    let moved=false;
    embedded.forEach((s,i)=>{
      const layer=model.layers[i];
      ride(s,i,layer);
      if (!layer.above||layer.ride) return;
      moved=s.present(layer)||moved;
      next.push({texture:s.output(),at:layer.above});
    });
    moved||=next.length!==lifted.length||next.some((l,i)=>l.texture!==lifted[i].texture||l.at.some((v,k)=>v!==lifted[i].at[k]));
    lifted=next;
    if (backing) backing.layers=next;
    return moved;
  }
  function scenes(model) {
    if (deferred) seen=model;
    if (!embedded.length||disposed) return false;
    const moved=lift(model);
    if (model.layers.some(l=>l.w&&l.h&&!l.above)) compose(model).catch(error=>{if (!disposed) console.error(error);});
    else if (busy) latest=model;
    return moved;
  }
  return {
    seat(el) { seat=el; },
    advance(model) {
      if (scenes(model)&&backing) backing.redraw(model.nodes[backingAt],model.signals);
    },
    draw(model) {
      const moved=scenes(model);
      for (const [i,s] of surfaces) {
        if (moved&&s===backing) s.redraw(model.nodes[i],model.signals);
        else s.draw(model.nodes[i],model.signals);
      }
    },
    destroy() { disposed=true;for (const r of riders) if (r) { r.ctx.unconfigure(); r.el.remove(); }for (const s of embedded) s.destroy();for (const s of surfaces.values()) s.destroy(); surfaces.clear(); }
  };
}

function surface({device,format},module,el,scene,pipe,paint,offscreen=false,layer=null) {
  const {solid,blend,post}=pipe;
  if (solid) pipe=solid;
  const ctx=offscreen?null:el.getContext('webgpu');
  if (!offscreen&&!ctx) throw Error('WebGPU context unavailable');
  ctx?.configure({device,format,alphaMode:'premultiplied',
    usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_DST});
  const buffer=(size,usage)=>device.createBuffer({size,usage:usage|GPUBufferUsage.COPY_DST});
  const upload=(offset,size,usage)=>{
    const b=buffer(size,usage);
    device.queue.writeBuffer(b,0,module.HEAPU8.subarray(offset,offset+size));
    return b;
  };
  const matrix=buffer(64,GPUBufferUsage.UNIFORM);
  const sampler=device.createSampler({magFilter:'linear',minFilter:'linear'});
  const params=solid?buffer(120*4,GPUBufferUsage.UNIFORM):null;
  let vertices,indices,depth,msaa,texture,group,attrs,source,postGroup,shadowTree,ping,written;
  const stageBuffers=post?.map(()=>buffer(120*4,GPUBufferUsage.UNIFORM))||[];
  function writeParams(effects){
    const same=(a,b)=>a.length===b.length&&a.every((v,i)=>v===b[i]);
    if (written&&same(written.data,effects.data)&&written.passes.every((p,i)=>same(p.values,effects.passes[i].values))) return;
    written=effects;
    const uniforms=new Float32Array(effects.data);
    device.queue.writeBuffer(params,0,uniforms);
    for(const [i,b] of stageBuffers.entries()){
      uniforms.set(effects.passes[i].values,4);
      device.queue.writeBuffer(b,0,uniforms);
    }
  }
  function bind(width,height,data,frame=false) {
    if (texture&&texture.width===width&&texture.height===(scene||frame?height:1024)) {
      device.queue.writeTexture({texture},data,{bytesPerRow:4*width},[width,height]);
      return;
    }
    texture?.destroy();
    texture=device.createTexture({size:[width,scene||frame||width===1?height:1024],format:frame?'bgra8unorm':'rgba8unorm',
      usage:GPUTextureUsage.TEXTURE_BINDING|GPUTextureUsage.COPY_DST});
    device.queue.writeTexture({texture},data,{bytesPerRow:4*width},[width,height]);
    bindResources();
  }
  function bindResources() {
    group=device.createBindGroup({layout:pipe.getBindGroupLayout(0),entries:[
      {binding:0,resource:{buffer:matrix}},{binding:1,resource:texture.createView()},
      {binding:2,resource:sampler},
      ...(solid?[{binding:3,resource:{buffer:params}},{binding:4,resource:{buffer:shadowTree}}]:[])
    ]});
  }
  if (scene) {
    if(solid) {
      shadowTree=upload(scene.effects.tree,scene.effects.rows*16,GPUBufferUsage.STORAGE);
      attrs=upload(scene.effects.buffer,scene.vertexCount*48,GPUBufferUsage.VERTEX);
      writeParams(scene.effects);
    }
    vertices=upload(scene.vertices,scene.vertexCount*32,GPUBufferUsage.VERTEX);
    indices=upload(scene.indices,scene.indexCount*4,GPUBufferUsage.INDEX);
  }
  const a=scene?.atlas;
  if (a) bind(a.width,a.height,module.HEAPU8.subarray(a.offset,a.offset+a.width*a.height*4));
  else bind(1,1,new Uint8Array([255,255,255,255]));
  const limit=device.limits.maxTextureDimension2D;
  let lastCamera,output,lastSignals,revision=scene?.version,readback,pixels,shown;
  // Whether the WASM slot holds what `output` shows.
  let read=true,kept,spare,keptTick,packed,layout=scene?.effects?.layout;
  const slots=[];
  // Offscreen targets keep one view, so Safari's GPU process gets fewer of them per frame.
  const views=new WeakMap();
  const viewOf=t=>{
    let v=views.get(t);
    if (!v) views.set(t,v=t.createView());
    return v;
  };
  function blendLayers(encoder,target,size,node) {
    const layers=this.layers;
    if (!layers?.length||!this.overlay) return;
    const pass=encoder.beginRenderPass({colorAttachments:[{view:target.createView(),loadOp:'load',storeOp:'store'}]});
    pass.setPipeline(this.overlay);
    const kx=size[0]/node.w, ky=size[1]/node.h;
    layers.forEach(({texture:image,at},i)=>{
      const [x,y,w,h,cx,cy,cw,ch,opacity]=at;
      const x0=Math.max(0,Math.round(cx*kx)), y0=Math.max(0,Math.round(cy*ky));
      const x1=Math.min(size[0],Math.round((cx+cw)*kx)), y1=Math.min(size[1],Math.round((cy+ch)*ky));
      if (x1<=x0||y1<=y0) return;
      const slot=slots[i]||(slots[i]={buffer:buffer(32,GPUBufferUsage.UNIFORM)});
      if (slot.image!==image) {
        slot.image=image;
        slot.group=device.createBindGroup({layout:this.overlay.getBindGroupLayout(0),entries:[
          {binding:0,resource:{buffer:slot.buffer}},{binding:1,resource:image.createView()},{binding:2,resource:sampler}]});
      }
      device.queue.writeBuffer(slot.buffer,0,new Float32Array([2*x/node.w-1,1-2*y/node.h,2*w/node.w,-2*h/node.h,opacity,0,0,0]));
      pass.setBindGroup(0,slot.group);
      pass.setScissorRect(x0,y0,x1-x0,y1-y0);
      pass.draw(6);
    });
    pass.end();
  }
  function updateBuffer(old,offset,bytes,usage) {
    if (old.size<bytes) {
      old.destroy();
      return upload(offset,bytes,usage);
    }
    device.queue.writeBuffer(old,0,module.HEAPU8.subarray(offset,offset+bytes));
    return old;
  }
  function readBack(encoder,w,h,size) {
    // One readback at a time runs per layer, so its buffers are kept.
    read=true;
    const stride=Math.ceil(w/64)*256;
    if (!readback||readback.size!==stride*h) {
      readback?.destroy();
      readback=device.createBuffer({size:stride*h,usage:GPUBufferUsage.MAP_READ|GPUBufferUsage.COPY_DST});
    }
    if (!pixels||pixels.length!==4*w*h) pixels=new Uint8Array(4*w*h);
    const source=readback, bytes=pixels;
    encoder.copyTextureToBuffer({texture:output},{buffer:source,bytesPerRow:stride},size);
    device.queue.submit([encoder.finish()]);
    return source.mapAsync(GPUMapMode.READ).then(()=>{
      const mapped=new Uint8Array(source.getMappedRange());
      if (stride===w*4) bytes.set(mapped.subarray(0,bytes.length));
      else for (let y=0;y<h;y++) bytes.set(mapped.subarray(y*stride,y*stride+w*4),y*w*4);
      source.unmap();
      if (format==='rgba8unorm') for(let n=0;n<bytes.length;n+=4) {
        const red=bytes[n];bytes[n]=bytes[n+2];bytes[n+2]=red;
      }
      return bytes;
    });
  }
  return {
    // Shows an embedded scene on a canvas of its own, without reading it back.
    forget() { read=false; },
    // Renders an embedded scene into its own texture. True when it changed.
    present(node) { return this.draw(node,null,true)===true; },
    output:()=>output,
    redraw(node,signals) { shown=null; this.draw(node,signals); },
    draw(node,signals,into=false) {
      const {w,h}=node;
      if (offscreen&&!scene) {
        const key=JSON.stringify([w,h,signals]);
        if (key===lastSignals) return;
        lastSignals=key;
      }
      // The runtime already sizes embedded scenes at the display density.
      const d=offscreen?1:Math.min(backingDensity(devicePixelRatio,coarse),limit/w,limit/h,Math.sqrt(4194304/(w*h)));
      const frame=node.canvas?.frame;
      // A frame drawn at the display density is presented pixel for pixel.
      const exact=frame&&!offscreen&&frame.width>w&&frame.width<=limit&&frame.height<=limit;
      const size=exact?[frame.width,frame.height]:[Math.max(1,Math.floor(w*d)),Math.max(1,Math.floor(h*d))];
      // The composed backing already has subpixel edge coverage. On a 1:1
      // BGRA canvas a direct copy avoids another full-size 4x MSAA resolve.
      // Scaled surfaces and custom geometry still use the filtered pipeline.
      if (ctx && frame && format==='bgra8unorm' &&
          frame.width===size[0] && frame.height===size[1]) {
        // `size` of the composed canvas counts the frames that changed.
        const key=[node.size,frame.pixels,size[0],size[1]].join();
        if (key===shown&&el.width===size[0]&&el.height===size[1]) {
          if (frame.dirty?.length===0&&frame.tick===keptTick+1) keptTick=frame.tick;
          return;
        }
        shown=key;
        if (el.width!==size[0]||el.height!==size[1]) [el.width,el.height]=size;
        if (msaa) {msaa.destroy(); msaa=null;}
        const stride=frame.width*4;
        const bytes=module.HEAPU8.subarray(frame.pixels,frame.pixels+stride*frame.height);
        // The GPU keeps the last frame, so only the rows painted since then travel.
        let whole=!frame.dirty||frame.tick!==keptTick+1;
        const same=kept&&frame.tick===keptTick;
        const keep=()=>device.createTexture({size,format,usage:GPUTextureUsage.COPY_SRC|GPUTextureUsage.COPY_DST});
        if (!kept||kept.width!==size[0]||kept.height!==size[1]) {
          kept?.destroy(); spare?.destroy();
          kept=keep(); spare=null;
          whole=true;
        } else if (same) whole=false;
        const dirty=same&&!whole?[]:frame.dirty;
        keptTick=frame.tick;
        if (whole) device.queue.writeTexture({texture:kept},bytes,{bytesPerRow:stride},size);
        else {
          // Scrolled content moves on the GPU, and only what was painted anew travels.
          if (frame.shift&&!same) {
            const [x,y,u,v,dy]=frame.shift, step=Math.abs(dy);
            spare||=keep();
            const move=device.createCommandEncoder();
            const copy=(sx,sy,dx,ddy,cw,ch)=>{
              if (cw>0&&ch>0) move.copyTextureToTexture({texture:kept,origin:[sx,sy]},{texture:spare,origin:[dx,ddy]},[cw,ch]);
            };
            copy(0,0,0,0,size[0],y);
            copy(0,y+v,0,y+v,size[0],size[1]-y-v);
            copy(0,y,0,y,x,v);
            copy(x+u,y,x+u,y,size[0]-x-u,v);
            if (dy<0) copy(x,y+step,x,y,u,v-step);
            else copy(x,y,x,y+step,u,v-step);
            // Uploads land before the next commands, so the move goes first.
            device.queue.submit([move.finish()]);
            [kept,spare]=[spare,kept];
          }
          for (const [x,y,u,v] of dirty) {
            if (u<=0||v<=0) continue;
            const from=y*stride+x*4, row=u*4;
            // Browsers walk every row of a strided upload, so narrow areas go packed.
            if (v>1&&row*2<stride) {
              if (!packed||packed.length<row*v) packed=new Uint8Array(Math.max(65536,row*v*2));
              for (let j=0;j<v;j++) packed.set(bytes.subarray(from+j*stride,from+j*stride+row),j*row);
              device.queue.writeTexture({texture:kept,origin:[x,y]},packed.subarray(0,row*v),{bytesPerRow:row},[u,v]);
              continue;
            }
            device.queue.writeTexture({texture:kept,origin:[x,y]},bytes.subarray(from,from+(v-1)*stride+row),{bytesPerRow:stride},[u,v]);
          }
        }
        const encoder=device.createCommandEncoder();
        const target=ctx.getCurrentTexture();
        encoder.copyTextureToTexture({texture:kept},{texture:target},size);
        blendLayers.call(this,encoder,target,size,node);
        device.queue.submit([encoder.finish()]);
        return;
      }
      shown=null;
      keptTick=undefined;
      if (!msaa||el.width!==size[0]||el.height!==size[1]) {
        [el.width,el.height]=size;
        depth?.destroy(); msaa?.destroy(); output?.destroy();
        if (offscreen) output=device.createTexture({size,format,usage:GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.COPY_SRC|GPUTextureUsage.TEXTURE_BINDING});
        const attachment=fmt=>device.createTexture({size,format:fmt,sampleCount:4,usage:GPUTextureUsage.RENDER_ATTACHMENT});
        msaa=attachment(format);
        if (post) {
          source?.destroy();
          const usage=GPUTextureUsage.RENDER_ATTACHMENT|GPUTextureUsage.TEXTURE_BINDING;
          source=device.createTexture({size,format,usage});
          depth=device.createTexture({size,format:'depth32float',sampleCount:4,usage});
          ping?.destroy();
          if(post.length>1) ping=device.createTexture({size,format,usage});
          postGroup=post.map((stage,i)=>device.createBindGroup({layout:stage.getBindGroupLayout(0),entries:[
            {binding:0,resource:{buffer:stageBuffers[i]}},{binding:1,resource:(i%2?ping:source).createView()},
            {binding:2,resource:sampler},{binding:3,resource:depth.createView()}
          ]}));
        } else if (scene||layer) depth=attachment('depth32float');
        lastCamera=null;
      }
      let batches=[];
      if (scene) {
        if (node.scene.version!==revision) {
          const s=node.scene;
          vertices=updateBuffer(vertices,s.vertices,s.vertexCount*32,GPUBufferUsage.VERTEX);
          // A pose of an opaque scene leaves its faces and materials as they were.
          const same=solid&&s.effects.layout!==undefined&&s.effects.layout===layout;
          if (!same) indices=updateBuffer(indices,s.indices,s.indexCount*4,GPUBufferUsage.INDEX);
          if(solid) {
            if (!same) {
              const previous=shadowTree;
              shadowTree=updateBuffer(previous,s.effects.tree,s.effects.rows*16,GPUBufferUsage.STORAGE);
              if(previous!==shadowTree) bindResources();
              attrs=updateBuffer(attrs,s.effects.buffer,s.vertexCount*48,GPUBufferUsage.VERTEX);
              layout=s.effects.layout;
            }
            writeParams(s.effects);
          }
          revision=s.version;
          lastCamera=null;
        }
        const camera=projection(node.scene,w,h);
        if (lastCamera&&camera.every((v,i)=>v===lastCamera[i])) {
          if (offscreen&&!into&&!read) return readBack(device.createCommandEncoder(),w,h,size);
          return;
        }
        lastCamera=camera;
        device.queue.writeBuffer(matrix,0,camera);
      } else {
        const frame=paint(node,signals);
        const {data,glyphs}=frame;
        batches=frame.batches;
        if (glyphs) bind(glyphs.width,glyphs.height,glyphs.data,glyphs.frame);
        if (data.length) {
          if (!vertices||vertices.size<data.byteLength) {
            vertices?.destroy();
            vertices=buffer(Math.max(4096,data.byteLength*2),GPUBufferUsage.VERTEX);
          }
          device.queue.writeBuffer(vertices,0,data);
        }
        device.queue.writeBuffer(matrix,0,new Float32Array([2/w,-2/h,0,0]));
      }
      const encoder=device.createCommandEncoder();
      const target=output||ctx.getCurrentTexture();
      const shownView=t=>t===target&&!output?t.createView():viewOf(t);
      const pass=encoder.beginRenderPass({colorAttachments:[{
        view:viewOf(msaa),resolveTarget:layer?undefined:shownView(source||target),
        clearValue:scene?scene.clear.map(x=>x/255):[0,0,0,0],loadOp:'clear',storeOp:layer?'store':'discard'
      }],depthStencilAttachment:scene?{view:viewOf(depth),depthClearValue:1,
        depthLoadOp:'clear',depthStoreOp:post?'store':'discard'}:undefined});
      pass.setPipeline(pipe);
      pass.setBindGroup(0,group);
      if (vertices) pass.setVertexBuffer(0,vertices);
      if (scene) {
        pass.setIndexBuffer(indices,'uint32');
        if (attrs) pass.setVertexBuffer(1,attrs);
        const count=node.scene.indexCount,opaque=node.scene.effects?.opaque??count;
        if (opaque) pass.drawIndexed(opaque);
        if (opaque<count) {
          pass.setPipeline(blend);
          pass.drawIndexed(count-opaque,1,opaque);
        }
      }
      else for (const {first,count,clip} of batches) {
        const [x,y,u,v]=clip.map((a,i)=>Math.round(a*size[i%2]/(i%2?h:w)));
        if (u>x&&v>y) {
          pass.setScissorRect(x,y,u-x,v-y);
          pass.draw(count,1,first);
        }
      }
      pass.end();
      if(layer){
        const mesh=encoder.beginRenderPass({
          colorAttachments:[{view:msaa.createView(),resolveTarget:target.createView(),
            loadOp:'load',storeOp:'discard'}],
          depthStencilAttachment:{view:depth.createView(),depthClearValue:1,
            depthLoadOp:'clear',depthStoreOp:'discard'}
        });
        layer.draw(mesh,signals);
        mesh.end();
      }
      if(post) for(const [i,stage] of post.entries()) {
        const dest=i+1===post.length?target:(i%2?source:ping);
        const screen=encoder.beginRenderPass({colorAttachments:[{
          view:shownView(dest),loadOp:'clear',storeOp:'store',clearValue:[0,0,0,0]
        }]});
        screen.setPipeline(stage);
        screen.setBindGroup(0,postGroup[i]);
        screen.draw(3);
        screen.end();
      }
      if (into) {
        read=false;
        device.queue.submit([encoder.finish()]);
        return true;
      }
      if (offscreen) return readBack(encoder,w,h,size);
      if (frame) blendLayers.call(this,encoder,target,size,node);
      device.queue.submit([encoder.finish()]);
    },
    destroy() {
      layer?.destroy();
      ctx?.unconfigure(); output?.destroy(); readback?.destroy(); kept?.destroy(); spare?.destroy();
      for (const slot of slots) slot?.buffer.destroy();
      for (const r of [matrix,vertices,indices,texture,depth,msaa,attrs,params,source,shadowTree,ping,...stageBuffers]) r?.destroy();
    }
  };
}
