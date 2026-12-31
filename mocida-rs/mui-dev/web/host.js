import createModule from './mui-web.js';
import {createRenderer} from './gpu.js';

import {createGraphics, createTilePresenter, warmGraphics} from './graphics.js';
import {wasmCompiler, heldAssets, assetLimit, ASSETS_LIMIT, declaredFonts, within} from './startup.js';
import {createBridge} from './bridge.js';
import {createTouchScroll, keepsTouch, backingDensity, unfoldLabels, createSheet} from './touch.js';

const color = n => '#' + ((n << 8 | n >>> 24) >>> 0).toString(16).padStart(8,'0');
const px = n => n + 'px';
const place = (el,b) => Object.assign(el.style, {left:px(b.x),top:px(b.y),width:px(b.w),height:px(b.h)});
const make = (tag, cls='') => Object.assign(document.createElement(tag), {className:cls});

function paintFallback(layer, boxes) {
  const gradients = [null,null,'linear-gradient(to bottom','linear-gradient(to right',
    'linear-gradient(to bottom right','linear-gradient(to bottom left',
    'radial-gradient(ellipse closest-side','conic-gradient(from 270deg'];
  layer.replaceChildren(...boxes.map(b => {
    const item = make('div');
    place(item,b);
    const gradient = gradients[b.mode];
    item.style.background = gradient ? gradient+', '+color(b.from)+', '+color(b.to)+')' : color(b.from);
    item.style.borderRadius = px(b.radius);
    if (b.border) item.style.boxShadow = 'inset 0 0 0 '+px(b.border)+' '+color(b.stroke);
    return item;
  }));
}

function paintBoxes(model) {
  const boxes = [];
  const solid = (c, from, radius, stroke=0, border=0) =>
    boxes.push({...c, from, to:from, mode:1, radius, stroke, border});
  for (const c of model.nodes) {
    if (c.parent >= 0) continue;
    switch (c.kind) {
      case 70:
        boxes.push({...c, from:c.color, to:c.value, radius:c.min, border:c.max/16, stroke:c.bold});
        break;
      case 2: solid(c,c.value ? 0xff687487 : 0xff1564be,10); break;
      // Editable fields own their translucent surface. Painting a second
      // rounded rectangle beneath it doubles the edge coverage.
      case 7:
        solid(c,0x408393a8,c.h/2);
        if (c.value) solid({...c,w:c.w*c.value/c.max},0xff1564be,c.h/2);
        break;
    }
  }
  return boxes;
}

const PRESS_DELAY=90; // ms a finger rests before its target shows the press

function pointer(el,initial,send) {
  let down=null,dragging=false,held=false,timer,waiting=false;
  const gesture=initial.kind===35;
  // Pooled composed targets change their accepted events between frames.
  const c={get value(){return (el.pointerModel||initial).value},get max(){return (el.pointerModel||initial).max},get min(){return (el.pointerModel||initial).min}};
  const accepts=n=>gesture?(c.value&(1<<(n-1))):((c.max||2)&(1<<n));
  const delta=e=>down?[Math.round(e.clientX-down.clientX),Math.round(e.clientY-down.clientY)]:[0,0];
  function emit(n,e,dir=0) {
    // A tap stands for the press, the click and the leave.
    if (!accepts(n===20?1:n)||!el.isConnected) return;
    // Embedded views can be scaled to fit the available page width.
    const view=el.closest('.mui'),root=view.getBoundingClientRect();
    if(!root.width||!root.height)return;
    const xy=[Math.round((e.clientX-root.left)*view.offsetWidth/root.width),
              Math.round((e.clientY-root.top)*view.offsetHeight/root.height+(el.rider?view.lag():0))];
    send(n,gesture?[...xy,...delta(e),dir].join(','):c.value?xy.join(','):'');
  }
  el.style.touchAction='none';
  // A finger on a composed target may be about to scroll: it hovers nothing and
  // presses only once it rests or lifts.
  const finger=e=>!gesture&&e.pointerType==='touch'&&el.target&&!keepsTouch(el);
  const press=()=>{ if (waiting) { waiting=false; clearTimeout(timer); emit(2,down); } };
  el.onpointerenter=e=>{ if (gesture||e.pointerType!=='touch'||!el.target) emit(gesture?8:3,e); };
  el.onpointerleave=e=>{ if (gesture||e.pointerType!=='touch'||!el.target) emit(gesture?9:4,e); };
  el.onpointerdown=e=>{
    if (!e.isPrimary||e.button) return;
    down=e; el.setPointerCapture(e.pointerId);
    if (finger(e)) {
      if (el.dataset.action!=='scroll'&&accepts(2)) { waiting=true; timer=setTimeout(press,PRESS_DELAY); }
    } else if (!gesture) emit(2,e);
    else if (accepts(3)) timer=setTimeout(()=>{held=true;emit(3,e);},c.min);
  };
  const direct=()=>el.dataset.action==='drag'||el.dataset.action==='slider';
  el.onpointermove=e=>{
    if (down&&finger(down)) return;
    if (!gesture&&(!down||!direct())) emit(5,e);
    if (!down||down.pointerId!==e.pointerId||(!gesture&&!(c.max&0x1c0))) return;
    if (!dragging&&Math.hypot(...delta(e))>=(gesture?c.max:direct()?1:4)) {
      clearTimeout(timer); dragging=true; emit(gesture?4:6,e);
    }
    if (dragging) emit(gesture?5:7,e);
  };
  function finish(e,cancel) {
    if (!down||down.pointerId!==e.pointerId) return;
    clearTimeout(timer);
    if (finger(down)) {
      const pressed=!waiting&&el.dataset.action!=='scroll'&&!!accepts(2);
      if (!cancel&&document.elementFromPoint(e.clientX,e.clientY)===el) {
        // A tap that showed no press is one event, so the page is drawn once.
        if (!pressed&&accepts(1)&&[5,7].includes(c.min)&&el.closest('.mui')?.taps) { waiting=false; emit(20,e); }
        else { press(); emit(1,e); emit(4,e); }
      } else if (pressed) emit(4,e);
      waiting=false; down=null; dragging=false; held=false;
      return;
    }
    if (dragging) {
      if (!cancel&&direct()) emit(7,e);
      emit(gesture?6:8,e);
      const [dx,dy]=delta(e);
      if (!cancel&&gesture&&Math.hypot(dx,dy)>=40)
        emit(7,e,Math.abs(dx)>Math.abs(dy)?(dx<0?1:2):(dy<0?3:4));
    } else if (!cancel&&!held&&document.elementFromPoint(e.clientX,e.clientY)===el) emit(1,e);
    else if (!gesture) emit(4,e);
    down=null; dragging=false; held=false;
  }
  // The touch scroll that follows clears a press that was already shown.
  el.release=()=>{
    if (!down) return;
    if (finger(down)) { clearTimeout(timer); waiting=false; down=null; return; }
    finish(down,true);
  };
  el.onpointerup=e=>finish(e,false);
  el.onlostpointercapture=el.onpointercancel=e=>finish(e,true);
  if (gesture) el.ondblclick=e=>emit(2,e);
}

function control(c, send) {
  let el;
  switch (c.kind) {
    case 1: el=make('span'); break;
    case 2:
      el=make('button');
      el.onclick=()=>send(1);
      break;
    case 3: case 8: case 90: {
      el=make('label');
      const box=make('input');
      box.type=c.kind===90?'radio':'checkbox';
      if (c.kind===90) {
        box.disabled=!!(c.max&1);
        el.classList.toggle('nav-choice',!!(c.max&2));
      }
      if (c.kind===3) box.setAttribute('role','switch');
      box.onchange=()=>send(+box.checked);
      el.append(box,document.createTextNode(c.text));
      break;
    }
    case 4:
      el=make('input');
      el.type='range';
      el.min=c.min;
      el.max=c.max;
      el.oninput=()=>send(el.valueAsNumber);
      break;
    case 5: case 32:
      el=make(c.kind===5?'input':'textarea');
      if (c.kind===5) {
        el.type=c.value?'password':'text';
        el.placeholder=c.asset;
      } else el.wrap=c.value?'off':'soft';
      el.maxLength=131072;
      el.oninput=()=>send(0,el.value);
      el.onkeydown=e=>{
        if (!c.max || e.isComposing) return;
        const action=c.kind===5 ? e.key==='Enter' :
          (e.ctrlKey||e.metaKey) && !e.shiftKey && !e.altKey && e.key.toLowerCase()==='s';
        if (action) { e.preventDefault(); if (!e.repeat) send(1); }
      };
      break;
    case 6: case 37: {
      el=make(c.kind===6?'img':'video');
      const url=new URL(c.asset,document.baseURI);
      if (url.origin!==location.origin) throw Error('MUI media must be same-origin');
      el.style.objectFit=['contain','cover','fill','none','none'][c.mode];
      if (c.mode===3) el.style.objectPosition='left top';
      if (c.kind===37) {
        el.playsInline=true;
        el.autoplay=!!(c.value&1);
        el.loop=!!(c.value&2);
        el.muted=!!(c.value&4);
        el.volume=c.max/1000;
        el.style.borderRadius=px(c.min);
      } else el.alt='';
      el.src=url.href;
      break;
    }
    case 7: el=make('progress'); el.max=c.max; break;
    case 9: {
      el=make('div');
      el.style.overflowX=c.value&1?'auto':'hidden';
      el.style.overflowY=c.value&2?'auto':'hidden';
      const content=make('div');
      content.style.height=px(c.content);
      content.style.width=px(c.min);
      el.append(content);
      break;
    }
    case 10: case 11: case 12: case 33: el=make('div','bar'); break;
    case 34:
      el=make('dialog');
      el.oncancel=e=>{e.preventDefault();send(0);};
      el.setAttribute('aria-label',c.text);
      break;
    case 35: case 71:
      el=make('div');
      pointer(el,c,send);
      break;
    case 36:
      el=make('div','drop');
      el.textContent=c.text;
      el.ondragover=e=>e.preventDefault();
      el.ondrop=e=>{
        e.preventDefault();
        for (const file of Array.from(e.dataTransfer.files).slice(0,128)) send(1,file.name);
      };
      break;
    case 38:
      el=make('iframe');
      el.setAttribute('sandbox','allow-scripts allow-forms');
      el.referrerPolicy='no-referrer';
      el.src=c.text;
      break;
    case 64:
      el=make('canvas','glass');
      el.style.borderRadius=px(c.min/16);
      if (c.bold) el.style.pointerEvents='auto';
      break;
    case 70: return null;
    case 72: case 100: el=make('canvas'); break;
    case 91:
      el=make(c.asset?'a':'button');
      if (c.asset) { el.href=c.asset; el.target='_blank'; el.rel='noopener noreferrer'; }
      el.onclick=()=>send(1);
      break;
    case 92: el=make('div','spinner'); el.setAttribute('role','progressbar'); break;
    case 93:
      el=make('div','popup');
      el.style.setProperty('--panel',color(c.color));
      break;
    default: throw Error('Unsupported MUI control '+c.kind);
  }
  el.classList.add('control');
  if (c.size) el.style.fontSize=px(c.size);
  if (c.bold) el.style.fontWeight='bold';
  if (c.italic) el.style.fontStyle='italic';
  if (c.font) el.style.fontFamily=c.font;
  if (c.kind===1) {
    if (c.color) el.style.color=color(c.color);
    const align=['left','center','right'][c.value&3];
    el.style.textAlign=align;
    el.style.justifyContent=align;
    if (c.value&4) el.style.whiteSpace='normal';
  }
  return el;
}

// Composed targets travel by transform, which leaves the layout of the page alone.
function moveTarget(el,c) {
  const s=el.style, was=el.spot||(el.spot=[]);
  const x=c.x+(el.dx||0), y=c.y+(el.dy||0);
  if (was[0]!==x||was[1]!==y) { s.transform=`translate(${x}px,${y}px)`; was[0]=x; was[1]=y; }
  if (was[2]!==c.w) { s.width=px(c.w); was[2]=c.w; }
  if (was[3]!==c.h) { s.height=px(c.h); was[3]=c.h; }
}

function sync(el,c,send) {
  if (!el) return;
  if (el.target||el.slides) moveTarget(el,c); else place(el,c);
  if (c.accessibility) {
    const {value,min,max}=c.accessibility;
    const role=c.accessibility.role;
    el.setAttribute('aria-disabled',String(!!c.accessibility.disabled));
    el.setAttribute('aria-label',c.accessibility.name);
    if (['switch','checkbox','radio'].includes(role)) el.setAttribute('aria-checked',String(+value!==0));
    else if(role==='slider') {
      el.setAttribute('aria-valuemin',min);
      el.setAttribute('aria-valuemax',max);
      el.setAttribute('aria-valuenow',value);
    }
  }
  switch(c.kind) {
    case 2: el.disabled=!!c.value; // fall through
    case 1:
      el.style.color=c.color?color(c.color):'';
      el.textContent=c.text;
      break;
    case 91: el.textContent=c.text; break;
    case 3: case 8: case 90:
      el.firstChild.checked=!!c.value; el.lastChild.data=c.text; break;
    case 7: el.style.opacity=c.parent<0?'0':'1'; // fall through
    case 4: el.value=c.value; break;
    case 5: case 32:
      // A TextArea with literal initial content keeps local edits.
      if (el.modelText!==c.text&&el.value!==c.text) el.value=c.text;
      el.modelText=c.text;
      break;
    case 10: case 11: case 12: case 33:
      if (el.children.length!==c.items.length) {
        el.replaceChildren(...c.items.map((_,i)=>{
          const b=make('button'); b.onclick=()=>send(i); return b;
        }));
      }
      c.items.forEach((text,i)=>{
        el.children[i].textContent=text;
        el.children[i].setAttribute('aria-pressed',String(i===c.value));
      });
      break;
    case 34:
      // A modal dialog is positioned against the viewport when in the top layer.
      const owner=el.parentElement.getBoundingClientRect();
      el.style.left=px(Math.max(0,Math.min(innerWidth-c.w,owner.left+c.x)));
      el.style.top=px(Math.max(0,Math.min(innerHeight-c.h,owner.top+c.y)));
      if (!c.value && el.open) el.close();
      if (c.value && !el.open && el.isConnected) el.showModal();
      break;
    case 93: el.hidden=!c.value; break;
  }
}

// Opens the address of a composed Button(href: ...) during the user gesture.
function openLink(href) {
  let url;
  try { url=new URL(href); } catch { return; }
  if (url.protocol==='mailto:') location.href=url.href;
  else if (['http:','https:'].includes(url.protocol)&&!url.username&&!url.password)
    window.open(url.href,'_blank','noopener,noreferrer');
}

// Composed targets are pooled and reused as branches appear and disappear.
function composedTarget(el,c,send) {
  const hidden=c.w<=1&&c.h<=1;
  if (c.kind===5) {
    el.classList.add('painted');
    el.hidden=hidden;
    if (c.color) el.style.color=color(c.color);
    return;
  }
  if (c.kind!==71) return;
  el.pointerModel=c;
  if (c.accessibility?.href) el.setAttribute('role','link');
  else el.removeAttribute('role');
  const action=['','scroll','slider','toggle','hover','drag','light','button','segments'][c.min]||'';
  el.dataset.action=action;
  el.style.cursor=[2,3,5,7,8].includes(c.min)?(c.min===5?'grab':'pointer'):'';
  el.hidden=hidden;
  if (c.accessibility) {
    el.tabIndex=0;
    // A finger or a mouse that focuses a target draws no ring around it.
    el.onfocus=()=>{ if (el.matches(':focus-visible')) { el.ringed=true; send(11,'1'); } };
    el.onblur=()=>{ if (el.ringed) { el.ringed=false; send(11,'0'); } };
    el.onkeydown=e=>{
      const kind=el.dataset.action;
      if (['slider','segments'].includes(kind)&&['ArrowLeft','ArrowRight','ArrowUp','ArrowDown','Home','End'].includes(e.key)) {
        e.preventDefault(); send(12,e.key);
      } else if (['toggle','button'].includes(kind)&&(e.key===' '||e.key==='Enter')) {
        e.preventDefault(); send(1);
      }
    };
  } else {
    el.removeAttribute('tabindex');
    for (const name of ['role','aria-label','aria-disabled','aria-checked','aria-valuemin','aria-valuemax','aria-valuenow']) el.removeAttribute(name);
    el.onfocus=el.onblur=el.onkeydown=null;
  }
}

// Each mount owns an isolated WASM module, signal environment and GPU device.
export const assetVersion = new URL(import.meta.url).search;

// Pages gives all parts of the renderer one content revision.
const locateFile=file=>new URL(file, import.meta.url).href + assetVersion;
const compileWasm=wasmCompiler(locateFile('mui_web.wasm'));
const quiet=work=>{ work.catch(()=>{}); return work; };

// Every mount after the first reuses the compiled runtime.
async function startModule(wasm) {
  let compiled;
  try { compiled=await compileWasm(wasm); }
  catch { return createModule({locateFile}); }
  let fail;
  const failed=new Promise((_,reject)=>{ fail=reject; });
  return Promise.race([failed,createModule({locateFile, instantiateWasm(imports,done) {
    WebAssembly.instantiate(compiled,imports).then(instance=>done(instance,compiled),fail);
    return {};
  }})]);
}

// Opens the GPU device on a canvas of its own. A loss before the mount is kept for it.
function startRenderer(warm) {
  const canvas=make('canvas');
  const held={canvas, lost:null, onLost:reason=>{ held.lost=reason??'lost'; }};
  held.ready=quiet(createRenderer(canvas,reason=>held.onLost(reason)));
  if (warm) held.ready.then(gpu=>warmGraphics(gpu,warm),()=>{});
  return held;
}

// Begins what a mount needs while the page still fetches its document.
// Pass the result to one mount as `prepared`. `gpu` tells whether WebGPU opened.
// `wasm` is the runtime already requested; `gpu: false` skips WebGPU;
// `scenes` compiles the pipelines of embedded scenes ahead, with the `passes` given.
export function prepare({wasm,gpu=true,scenes=false,passes=[]}={}) {
  const renderer=gpu?startRenderer({scenes,passes}):null;
  const held={
    module:quiet(startModule(wasm)),
    renderer,
    gpu:renderer?renderer.ready.then(()=>true,()=>false):Promise.resolve(false),
    used:false,
    release() {
      if (held.used) return;
      held.used=true;
      renderer?.ready.then(g=>g.destroy(),()=>{});
    },
  };
  return held;
}

export async function mount(root, source, {painters={},onSignals,onLost,documentFlow=false,viewport=false,nativeScroll,
  prepared=null,assets=null,fetcher,awaitReply=0,deferScenes=false,gpu:useGpu=true}={}) {
  if (source.includes('\0') || new TextEncoder().encode(source).length>512*1024)
    throw Error('Expected a UTF-8 MUI document up to 512 KiB without NUL bytes');
  const early=prepared&&!prepared.used?prepared:null;
  if (early) early.used=true;
  const renderer=!useGpu?null:early?early.renderer:startRenderer();
  if (early?.renderer&&!useGpu) early.renderer.ready.then(g=>g.destroy(),()=>{});
  const dropGpu=()=>renderer?.ready.then(g=>g.destroy(),()=>{});
  const holding=heldAssets(assets);
  const faces=new Map();
  const font=([family,path])=>{
    const key=family+'\n'+path;
    if (!faces.has(key)) faces.set(key,quiet((async()=>{
      const url=new URL(path,document.baseURI);
      if (url.origin!==location.origin||/[%?#\\]/.test(path)) throw Error('Invalid MUI font URL');
      const bytes=(await holding)(path);
      return new FontFace(family,bytes||'url("'+url.href+'")').load();
    })()));
    return faces.get(key);
  };
  for (const face of declaredFonts(source)) font(face);
  let module;
  try { module=await (early?early.module:startModule()); }
  catch (error) { dropGpu(); throw error; }
  // After the first frame the runtime lists only the controls that changed,
  // [x,y,w,h] for those that only moved (a fifth 1 when they ride the Scroll),
  // null for signals and labels held already and true for scene effects held already.
  let known, knownSignals, knownLayers=[], knownWords=[];
  const call=(name,args)=>{
    const invoke=module.cwrap('mui_'+name,'string',args);
    return (...values)=>{
      const response=JSON.parse(invoke(...values));
      if (response.error) throw Error(response.error);
      const layers=response.layers;
      if (layers) {
        for (let i=0;i<layers.length;i++) {
          const scene=layers[i].scene;
          if (scene===true) layers[i].scene=knownLayers[i].scene;
          else if (scene?.effects===true) scene.effects=knownLayers[i].scene.effects;
        }
        knownLayers=layers;
      }
      if (response.changed) {
        const nodes=known.slice(), changed=[];
        for (const [i,n] of response.changed) {
          changed.push(i);
          if (Array.isArray(n)) nodes[i]={...known[i],x:n[0],y:n[1],w:n[2],h:n[3],ride:n[4]===1};
          else {
            const f=n.canvas?.frame;
            if (f) f.labels=f.labels===null?known[i].canvas.frame.labels:unfoldLabels(known[i].canvas.frame.labels,f.labels);
            if (f?.sheet) f.sheet.labels=knownWords=f.sheet.labels===null?knownWords:unfoldLabels(knownWords,f.sheet.labels);
            else if (f) knownWords=[];
            nodes[i]=n;
          }
        }
        response.nodes=known=nodes;
        response.changed=changed;
      } else if (response.nodes) known=response.nodes;
      if (response.nodes) {
        if (response.signals===null) response.signals=knownSignals;
        else knownSignals=response.signals;
      }
      return response;
    };
  };
  const event=call('event',['number','number','string']);
  const resize=call('resize',['number','number']);
  let total=0;
  const base=new URL('.',document.baseURI).href;
  const keep=(path,bytes)=>{
    const file='/mui/'+path;
    module.FS.mkdirTree(file.slice(0,file.lastIndexOf('/')));
    module.FS.writeFile(file,bytes);
  };
  async function load([path,url]) {
    const res=await fetch(url,{redirect:'error'});
    if (!res.ok) throw Error(path+' HTTP '+res.status);
    const limit=assetLimit(path);
    const reader=res.body.getReader(), parts=[];
    let length=0;
    while (true) {
      const {done,value}=await reader.read();
      if (done) break;
      length+=value.length; total+=value.length;
      if (length>limit||total>ASSETS_LIMIT) {await reader.cancel();throw Error('MUI asset too large');}
      parts.push(value);
    }
    const bytes=new Uint8Array(length);
    let at=0;
    for (const part of parts) { bytes.set(part,at); at+=part.length; }
    keep(path,bytes);
  }
  const density=module.cwrap('mui_density',null,['number']);
  const coarse=matchMedia('(pointer: coarse)').matches;
  const ratio=()=>backingDensity(devicePixelRatio,coarse);
  let initial;
  try {
    const paths=call('resources',['string'])(source);
    module.FS.mkdirTree('/mui');
    const held=await holding;
    const missing=[];
    for (const path of paths) {
      const url=new URL(path,document.baseURI);
      if (url.origin!==location.origin||!url.href.startsWith(base))
        throw Error('Invalid MUI asset URL');
      const bytes=held(path);
      if (!bytes) { missing.push([path,url]); continue; }
      total+=bytes.length;
      if (bytes.length>assetLimit(path)||total>ASSETS_LIMIT) throw Error('MUI asset too large');
      keep(path,bytes);
    }
    // Assets arrive together, a few at a time.
    let nextAsset=0;
    await Promise.all(Array.from({length:Math.min(8,missing.length)},async()=>{
      while (nextAsset<missing.length) await load(missing[nextAsset++]);
    }));
    density(ratio());
    initial=call('mount',['string'])(source);
  } catch (error) { dropGpu(); throw error; }
  // The runtime sends whole labels until a host says it reads runs, so a host
  // left in a browser cache by an earlier release still shows its text.
  if (initial.runs) event(0,17,'');
  // On touch screens the browser scrolls the content of a Scroll by itself.
  const native=!!(initial.sheets&&(nativeScroll??coarse)&&initial.nodes[0]?.canvas?.frame);
  if (native) {
    const {changed,...first}=event(0,18,'');
    Object.assign(initial,first);
  }
  const view=make('div',initial.dark?'mui dark':'mui');
  let fonts;
  try { fonts=await Promise.all(initial.fonts.map(font)); }
  catch (error) { dropGpu(); throw error; }
  if (initial.background) view.style.background='rgb('+initial.background.slice(0,3).join(',')+')';
  // The same portable optical recipes used by Win32, GTK and AppKit.
  // WASM owns a bounded scratch tile. Copy it before the next call.
  const reduced=matchMedia('(prefers-reduced-transparency: reduce)').matches;
  const material=module.cwrap('mui_material','number',['number','number','number','number','number']);
  function tile(el,index,u=-1,v=-1) {
    const ptr=material(index,u,v,devicePixelRatio,+reduced);
    if (!ptr) throw Error('Invalid MUI material');
    const heap=module.HEAPU8.buffer;
    const [w,h,offset]=new Uint32Array(heap,ptr,3);
    if (el.width!==w||el.height!==h) { el.width=w; el.height=h; }
    const pixels=new Uint8ClampedArray(heap,offset,w*h*4);
    el.getContext('2d').putImageData(new ImageData(pixels,w,h),0,0);
  }
  if (initial.material) {
    const background=make('canvas');
    view.dataset.material=initial.material;
    tile(background,-1);
    view.append(background);
  }
  const canvas=renderer?renderer.canvas:make('canvas'), fallback=make('div','paint');
  canvas.setAttribute('aria-hidden','true');
  view.append(canvas,fallback);
  let model=initial, gpu, graphics, raf, disposed=false;
  const controls=[];
  const composed=initial.nodes[0]?.canvas?.frame;
  const labels=make('div','labels');
  let tick,motion,paintedAt=-Infinity;
  let touch=null, sheet=null, guard=()=>{};
  view.taps=!!initial.sheets;
  if (native) {
    sheet=createSheet({heap:()=>module.HEAPU8.buffer, frame:f=>requestAnimationFrame(f),
      follow:y=>{ if (!disposed) render(event(0,19,String(y))); },
      moving:()=>{ wheeledAt=touchedAt=performance.now(); if (!motion&&!sceneWait) animateScenes(); }});
    // Input lands where the runtime believes the content is.
    view.lag=()=>{ sheet.sync(); return sheet.active?sheet.offset-sheet.at[5]:0; };
  }
  const onSheet=e=>!!sheet?.active&&sheet.box.contains(e.target);
  let wheel=0,wheelX=0,wheelY=0,wheelPrecise=false,wheeledAt=-Infinity,hover=null,touchedAt=-Infinity,settle=0;
  if (composed) {
    labels.style.pointerEvents='none';
    if (initial.nodes[1]?.kind===71) {
      let fraction=0;
      view.onwheel=e=>{
        if(e.ctrlKey || !e.deltaY || model.nodes[1]?.min!==1 || onSheet(e)) return;
        const b=view.getBoundingClientRect();
        if(!b.width || !b.height) return;
        e.preventDefault();
        const unit=e.deltaMode===1?16:e.deltaMode===2?model.height:model.height/b.height;
        // Precision trackpads can deliver a fraction of a point per event.
        fraction+=e.deltaY*unit;
        const delta=Math.trunc(fraction);
        fraction-=delta;
        if(!delta) return;
        // Wheel steps of one refresh go together.
        wheeledAt=performance.now();
        wheelX=Math.round((e.clientX-b.left)*model.width/b.width);
        wheelY=Math.round((e.clientY-b.top)*model.height/b.height);
        wheelPrecise=(wheel?wheelPrecise:true)&&Math.abs(delta)<16;
        wheel+=delta;
        if(!tick) tick=requestAnimationFrame(nextFrame);
      };
      let swallowed=false, caught=false;
      touch=createTouchScroll({
        glide:!matchMedia('(prefers-reduced-motion: reduce)').matches,
        begin:el=>{ el.release?.(); swallowed=true; },
        scroll:(x,y,dy)=>{
          if (disposed||model.nodes[1]?.min!==1) return false;
          const before=model.nodes[0].canvas.frame.tick;
          wheeledAt=touchedAt=paintedAt=performance.now();
          render(event(1,9,x+','+y+','+dy+',2'));
          return model.nodes[0].canvas.frame.tick!==before;
        },
      });
      // The view stays put while a finger is down, so it is measured once per touch.
      let box=null;
      const spot=(e,fresh)=>{
        if (fresh||!box) box=view.getBoundingClientRect();
        return [Math.round((e.clientX-box.left)*model.width/(box.width||1)),Math.round((e.clientY-box.top)*model.height/(box.height||1))];
      };
      view.addEventListener('pointerdown',e=>{
        if (e.pointerType!=='touch') { touch.stop(); return; }
        if (!e.isPrimary) return;
        swallowed=caught=false;
        if (onSheet(e)) { touch.stop(); return; }
        if (keepsTouch(e.target,document.activeElement)) { touch.stop(); return; }
        if (touch.down(e.pointerId,...spot(e,true),e.timeStamp,e.target)) { swallowed=caught=true; e.stopPropagation(); }
      },true);
      view.addEventListener('pointermove',e=>{
        if (e.pointerType!=='touch') return;
        if (touch.move(e.pointerId,...spot(e),e.timeStamp)) e.stopPropagation();
      },true);
      const lift=(e,cancelled)=>{
        if (e.pointerType!=='touch') return;
        if (touch.up(e.pointerId,e.timeStamp,cancelled)) e.stopPropagation();
        if (caught) { caught=false; e.stopPropagation(); }
      };
      view.addEventListener('pointerup',e=>lift(e,false),true);
      view.addEventListener('pointercancel',e=>lift(e,true),true);
      // A swipe that began on a text field must not open the keyboard.
      const hold=e=>{ if (swallowed&&e.cancelable) e.preventDefault(); };
      const done=e=>{ hold(e); swallowed=false; };
      // Listeners that may cancel a touch make the browser wait for them before it
      // scrolls, so they leave while the browser scrolls by itself.
      guard=on=>{
        const how=on?'addEventListener':'removeEventListener';
        view[how]('touchend',done,{passive:false});
        view[how]('touchmove',hold,{passive:false});
      };
      guard(true);
    }
  }
  // Labels keep their element while their text stays, so scrolling only moves them.
  // Labels with one clip share a clipping box; a label clipped to its own box clips itself.
  // Each box holds a sheet that moves as one when its labels travel together.
  let shownLabels=[], shownList;
  const parked=[];
  const groups=new Map();
  function sheetOf(box,x,y,w,h) {
    const sheet=make('div','sheet');
    box.append(sheet);
    return {box,sheet,x,y,w,h,at:0,step:0,used:true};
  }
  const open=sheetOf(labels,0,0,0,0);
  function newLabel() {
    const span=make('span','label'), line=make('span');
    span.append(line);
    return {span,line,style:span.style,was:null,x:NaN,y:NaN,clip:'none',group:null,font:null};
  }
  function placeLabel(label,l,group,own) {
    const was=label.was, s=label.style;
    const lx=l[1]-group.x, ly=l[2]-group.y-group.at;
    if (Math.abs(lx-label.x)<1e-3&&Math.abs(ly-label.y)<1e-3) {
      if (was===l) return;
    } else {
      s.transform=`translate(${lx}px,${ly}px)`;
      label.x=lx; label.y=ly;
    }
    if (was===l) return;
    if (!was||was[0]!==l[0]) label.line.textContent=l[0];
    if (!was||was[3]!==l[3]) s.fontSize=px(l[3]);
    const face=typeof l[l.length-1]==='string'?l[l.length-1]:'';
    if (label.font!==face) {
      s.fontFamily=face?'"'+face.replace(/["\\]/g,'')+'", sans-serif':'';
      label.font=face;
    }
    if (!was||was[4]!==l[4]) s.color=color(l[4]);
    if (!was||was[5]!==l[5]) s.fontWeight=l[5]?'600':'400';
    if (!was||was[6]!==l[6]) s.width=l[6]===undefined?'auto':px(l[6]);
    if (!was||was[7]!==l[7]) s.height=l[7]===undefined?'auto':px(l[7]);
    if (!was||was[8]!==l[8]) {
      s.display=l[8]?'flex':'block';
      s.justifyContent=l[8]===2?'center':'start';
      label.line.style.textBox=l[8]?'trim-both cap alphabetic':'normal';
    }
    let clip='none';
    if (own) {
      // Edges that the clipping box already cuts need no clip of their own.
      const boxed=group!==open&&group!==sheetGroup;
      const top=boxed&&l[10]<=group.y?0:l[10]-l[2];
      const right=boxed&&l[9]+l[11]>=group.x+group.w?0:l[1]+l[6]-l[9]-l[11];
      const bottom=boxed&&l[10]+l[12]>=group.y+group.h?0:l[2]+l[7]-l[10]-l[12];
      const left=boxed&&l[9]<=group.x?0:l[9]-l[1];
      if (top||right||bottom||left) clip=`inset(${top}px ${right}px ${bottom}px ${left}px)`;
    }
    if (clip!==label.clip) { s.clipPath=clip; label.clip=clip; }
    label.was=l;
  }
  function clipGroup(x,y,w,h) {
    for (const g of groups.values()) if (g.x===x&&g.y===y&&g.w===w&&g.h===h) { g.used=true; return g; }
    const g=sheetOf(make('div','clip'),x,y,w,h);
    Object.assign(g.box.style,{transform:`translate(${x}px,${y}px)`,width:px(Math.max(0,w)),height:px(Math.max(0,h))});
    labels.append(g.box);
    groups.set(g,g);
    return g;
  }
  const faceOf=l=>typeof l[l.length-1]==='string'?l[l.length-1]:'';
  const same=(a,b)=>a[0]===b[0]&&a[1]===b[1]&&a[3]===b[3]&&faceOf(a)===faceOf(b);
  function updateLabels(frame) {
    const next=frame.labels;
    if (next===shownList) return;
    shownList=next;
    // Most labels keep their order, so look a little ahead before searching.
    const used=new Array(next.length);
    let from=0, free=null;
    for (let i=0;i<next.length;i++) {
      const l=next[i];
      let found;
      for (let k=from,end=Math.min(shownLabels.length,from+8);k<end;k++) {
        const c=shownLabels[k];
        if (!c.taken&&same(c.was,l)) { found=c; from=k+1; break; }
      }
      if (!found) {
        if (!free) {
          free=new Map();
          for (const c of shownLabels) if (!c.taken) {
            const list=free.get(c.was[0]);
            if (list) list.push(c); else free.set(c.was[0],[c]);
          }
        }
        found=free.get(l[0])?.find(c=>!c.taken&&same(c.was,l));
      }
      if (found) { found.taken=true; used[i]=found; }
    }
    const spare=shownLabels.filter(c=>!c.taken);
    for (const g of groups.values()) { g.used=false; g.step=0; }
    open.step=0;
    const owners=new Array(next.length), owns=new Array(next.length);
    for (let i=0;i<next.length;i++) {
      const l=next[i];
      // A clip inside the label's own box travels with it.
      const own=l[8]!==undefined&&l[9]>=l[1]&&l[10]>=l[2]&&l[9]+l[11]<=l[1]+l[6]&&l[10]+l[12]<=l[2]+l[7];
      owns[i]=own;
      if (l[8]===undefined) owners[i]=open;
      else if (!own) owners[i]=clipGroup(l[9],l[10],l[11],l[12]);
    }
    for (let i=0;i<next.length;i++) {
      const l=next[i];
      let group=owners[i];
      if (!group) {
        // A caption inside a clipping box rides along with that box.
        group=open;
        for (const g of groups.values()) {
          if (g.used&&l[9]>=g.x&&l[10]>=g.y&&l[9]+l[11]<=g.x+g.w&&l[10]+l[12]<=g.y+g.h&&(group===open||g.w*g.h<group.w*group.h)) group=g;
        }
        owners[i]=group;
      }
      const label=used[i];
      if (label&&label.group===group&&!group.step&&label.was[2]!==l[2]) group.step=l[2]-label.was[2];
    }
    for (const g of [open,...groups.values()]) if (g.step) {
      g.at+=g.step;
      // Keep the sheet near its origin so the sums stay exact.
      if (Math.abs(g.at)>8192) g.at=0;
      g.sheet.style.transform=`translateY(${g.at}px)`;
    }
    for (let i=0;i<next.length;i++) {
      const group=owners[i];
      let label=used[i];
      if (!label) {
        // A label that comes back into view finds its own element again.
        const l=next[i];
        const k=parked.findIndex(c=>same(c.was,l));
        if (k>=0) { label=parked.splice(k,1)[0]; label.style.visibility=''; }
        else if (spare.length) label=spare.pop();
        else if (parked.length) { label=parked.shift(); label.style.visibility=''; }
        else label=newLabel();
        used[i]=label;
      }
      label.taken=false;
      if (label.group!==group) { group.sheet.append(label.span); label.group=group; }
      placeLabel(label,next[i],group,owns[i]);
    }
    for (const label of spare) {
      label.style.visibility='hidden';
      parked.push(label);
    }
    while (parked.length>64) parked.shift().span.remove();
    for (const g of groups.values()) if (!g.used) {
      g.box.remove(); groups.delete(g);
      for (let k=parked.length-1;k>=0;k--) if (parked[k].group===g) parked.splice(k,1);
    }
    shownLabels=used;
  }
  // Labels of a sheet stay where they are in the content.
  let words=[], wordList=null;
  const sheetGroup={x:0,y:0,w:0,h:0,at:0};
  function updateWords(next,at) {
    if (next===wordList) return;
    wordList=next;
    sheetGroup.w=at[3]; sheetGroup.h=1e7;
    const used=new Array(next.length);
    let from=0, free=null;
    for (let i=0;i<next.length;i++) {
      const l=next[i];
      let found;
      for (let k=from,end=Math.min(words.length,from+8);k<end;k++) {
        const c=words[k];
        if (!c.taken&&(c.was===l||same(c.was,l))) { found=c; from=k+1; break; }
      }
      if (!found) {
        if (!free) {
          free=new Map();
          for (const c of words) if (!c.taken) {
            const list=free.get(c.was[0]);
            if (list) list.push(c); else free.set(c.was[0],[c]);
          }
        }
        found=free.get(l[0])?.find(c=>!c.taken&&same(c.was,l));
      }
      if (found) { found.taken=true; used[i]=found; }
    }
    const spare=words.filter(c=>!c.taken);
    for (let i=0;i<next.length;i++) {
      const l=next[i];
      let label=used[i];
      if (!label) {
        label=used[i]=spare.pop();
        if (!label) { label=used[i]=newLabel(); sheet.labels.append(label.span); }
      }
      label.taken=false;
      if (label.was===l) continue;
      // Only a clip that cuts into the label, or ends at its box, needs a clip of its own.
      const cut=l[8]!==undefined&&(l[9]>l[1]+0.5||l[10]>l[2]+0.5||l[9]+l[11]<l[1]+l[6]-0.5||l[10]+l[12]<l[2]+l[7]-0.5||
        l[9]>=l[1]&&l[10]>=l[2]&&l[9]+l[11]<=l[1]+l[6]&&l[10]+l[12]<=l[2]+l[7]);
      placeLabel(label,l,sheetGroup,cut);
    }
    for (const label of spare) label.span.remove();
    words=used;
  }
  const groupId=crypto.randomUUID?.() || Math.random().toString(36).slice(2);
  let backdrop=[];
  function paint() {
    // Embedded documents let CSS lay out real form controls. Only custom
    // graphics need a GPU pass, with their own transparent presentation.
    if (documentFlow) { graphics?.draw(model); return; }
    // A composed frame covers the page, so its backdrop only follows the size.
    if (!composed||backdrop[0]!==model.width||backdrop[1]!==model.height||backdrop[2]!==model.dark||backdrop[3]!==devicePixelRatio||backdrop[4]!==!!gpu) {
      backdrop=[model.width,model.height,model.dark,devicePixelRatio,!!gpu];
      const boxes=paintBoxes(model);
      // A clear backdrop with nothing on it needs no full-size surface.
      const clear=composed&&!boxes.length&&(initial.material||initial.background?.[3]===0);
      if (gpu&&clear) { gpu.draw(1,1,model.dark,boxes,[0,0,0,0]); canvas.style.visibility='hidden'; }
      else if (gpu) { canvas.style.visibility=''; gpu.draw(model.width,model.height,model.dark,boxes,initial.material?[0,0,0,0]:initial.background); }
      else paintFallback(fallback,boxes);
    }
    graphics?.draw(model);
  }
  function invalidate() {
    if (!raf&&!disposed) raf=requestAnimationFrame(()=>{raf=0;graphics?.draw(model);});
  }
  function useFallback(reason,expected=false) {
    if (disposed) return;
    const lost=!!gpu;
    graphics?.destroy();
    if (graphics&&composed&&!standalone) {
      // A canvas that held a WebGPU context takes no other, so a new one shows the frame.
      const old=controls[0], flat=old.cloneNode(false);
      flat.dataset.renderer='2d';
      old.replaceWith(flat);
      controls[0]=flat;
      const tiles=createTilePresenter(()=>module.HEAPU8.buffer,flat);
      graphics={advance(){},draw:m=>tiles.draw(m.nodes[0]),destroy(){}};
    } else if (graphics) {
      graphics=null;
      const alert=make('div');
      alert.setAttribute('role','alert');
      alert.textContent='WebGPU indisponível. Recarregue para restaurar os gráficos.';
      root.before(alert);
    }
    if (!expected) console.warn('MocidaUI: using CSS fallback', reason);
    gpu?.destroy();
    gpu=null;
    canvas.hidden=true;
    view.dataset.renderer='css';
    paint();
    // A page that can mount again may get a new device.
    if (lost&&onLost) onLost(reason);
  }
  try {
    if (!renderer) throw Error('WebGPU turned off by the page');
    gpu=await renderer.ready;
    if (renderer.lost!==null) { gpu.destroy(); gpu=null; throw Error(renderer.lost); }
    renderer.onLost=useFallback;
    view.dataset.renderer='webgpu'; view.dataset.adapter=gpu.vendor;
  }
  catch (error) {
    // A flat form can keep functioning in CSS. A 3D scene needs a device.
    if (initial.layers?.length || initial.nodes.some(c=>c.scene)) throw error;
    useFallback(error.message,!useGpu);
  }

  function flushWheel() {
    if (!wheel||disposed) return false;
    const delta=wheel;
    wheel=0;
    render(event(1,9,wheelX+','+wheelY+','+delta+(wheelPrecise&&Math.abs(delta)>=16?',1':'')));
    return true;
  }
  function flushHover() {
    const at=hover;
    hover=null;
    if (!at||disposed) return false;
    paintedAt=performance.now();
    render(event(...at));
    return true;
  }
  let pendingMove;
  function flushMove() {
    const move=pendingMove;
    pendingMove=null;
    if (move&&!disposed) {
      paintedAt=performance.now();
      render(event(...move));
    }
  }
  const send=i=>(value,text='')=>{
    if(disposed) return;
    // Composed drags use absolute coordinates. Sample the newest position
    // once per refresh, even for high-rate mice. Deliver the final position
    // before release. Discrete actions and ordinary gesture streams stay synchronous.
    if (composed&&i!==0) {
      if (sheet?.active) sheet.sync();
      const kind=model.nodes[i]?.min;
      // Entering and leaving only tell where the pointer is. While the page
      // scrolls under it, the latest place waits until the motion ends.
      if ((value===3||value===4)&&[2,3,4,6,7,8].includes(kind)) {
        if (pendingMove?.[1]===7) flushMove();
        pendingMove=null;
        hover=[i,value,text];
        if(!tick) tick=requestAnimationFrame(nextFrame);
        return;
      }
      if ((value===7&&[2,5,6].includes(kind))||(value===5&&[2,3,5,6,7,8].includes(kind))) {
        if (value===5&&hover) { hover=[i,value,text]; return; }
        if (pendingMove&&(pendingMove[0]!==i||pendingMove[1]!==value)) flushMove();
        pendingMove=[i,value,text];
        if(!tick) tick=requestAnimationFrame(nextFrame);
        return;
      }
      flushWheel();
      flushHover();
      flushMove();
    }
    // A wheel burst can update only the destination. Keep the animation
    // clock advancing even when a new wheel event precedes every refresh.
    if(composed&&i!==0&&value!==9) paintedAt=performance.now();
    const target=composed&&i!==0&&(value===1||value===20)?model.nodes[i]?.accessibility:null;
    if (target?.href&&!target.disabled) openLink(target.href);
    render(event(i,value,text));
  };
  function nextFrame(timestamp) {
    tick=0;
    if(disposed) return;
    if(wheel) {
      const before=model.nodes[0].canvas.frame.tick;
      flushWheel();
      if(!tick&&(hover||pendingMove)) tick=requestAnimationFrame(nextFrame);
      else schedule();
      // A glide already under way only took the new destination.
      if(model.nodes[0].canvas.frame.tick!==before) return;
      cancelAnimationFrame(tick); tick=0;
    }
    if(hover) {
      if(performance.now()-wheeledAt<250&&model.nodes[0].value) {
        tick=requestAnimationFrame(nextFrame);
        send(0)(10);
        return;
      }
      flushHover();
      if(pendingMove&&!tick) tick=requestAnimationFrame(nextFrame);
      return;
    }
    if(pendingMove) {flushMove(); return;}
    if(!model.nodes[0].value) return;
    if(model.nodes[0].canvas.frame.settle) { schedule(); return; }
    // Browsers dispatch pointer moves just before rAF. The pointer event
    // already advanced the clock and presented a frame in that interval.
    if(timestamp-paintedAt<5) tick=requestAnimationFrame(nextFrame);
    else send(0)(10);
  }
  // A scrolled page that only waits to rest asks for that one frame when it is due.
  function schedule() {
    if (tick||disposed||!model.nodes[0].value) return;
    const wait=model.nodes[0].canvas.frame.settle;
    if (!wait) { tick=requestAnimationFrame(nextFrame); return; }
    clearTimeout(settle);
    settle=setTimeout(()=>{
      settle=0;
      if (disposed||tick||!model.nodes[0].value) return;
      if (touch?.active&&performance.now()-touchedAt<180) { schedule(); return; }
      send(0)(10);
    },wait+4);
  }
  let sceneAt=-Infinity, sceneCost=0, sceneWait=0;
  const standalone=initial.nodes.some(n=>n.scene);
  // Embedded scenes move at most 60 times a second, half as often while the page
  // scrolls, and slower on machines where each pose costs much.
  // Under a finger they hold their pose, so every refresh goes to the scroll.
  // Scenes on a sheet travel with it and keep moving, at up to 30 poses a second on touch screens.
  const scenePace=now=>Math.max(sheet?.active?(coarse?30:15):now-touchedAt<200?200:now-wheeledAt<250?30:coarse?30:15,Math.min(100,sceneCost*6));
  // A scene that the browser scrolled out of view waits there.
  const inSight=l=>{
    if (!l.ride||!l.above||!sheet?.active) return true;
    const y=sheet.offset;
    return l.above[1]+l.above[3]>y&&l.above[1]<y+sheet.at[4];
  };
  function moveScenes(now,show) {
    sceneAt=now;
    const start=performance.now();
    show(event(0,16,'').layers);
    sceneCost+=(performance.now()-start-sceneCost)*0.2;
  }
  function animateScenes() {
    if (motion||sceneWait||disposed) return;
    const scenes=standalone&&model.nodes.some(n=>n.scene?.moving);
    if (!scenes&&!model.layers.some(l=>l.scene?.moving&&inSight(l))) return;
    const wait=composed&&!scenes?sceneAt+scenePace(performance.now())-performance.now():0;
    if (wait>20) {
      sceneWait=setTimeout(()=>{sceneWait=0;animateScenes();},wait-10);
      return;
    }
    motion=requestAnimationFrame(timestamp=>{
      motion=0;
      if (disposed) return;
      // Embedded scenes only move their own layer until the GPU hands it back.
      if (!composed||scenes) { send(0)(14); return; }
      // While the page draws, its own frames carry the scenes along.
      if (!tick&&timestamp-sceneAt>=scenePace(timestamp)) {
        moveScenes(timestamp,layers=>{
          model={...model,layers};
          graphics?.advance(model);
        });
      }
      animateScenes();
    });
  }
  let synced=false, bridge, shownNodes;
  const glass=initial.nodes.some(c=>c.kind===64);
  // Targets of a Scroll sit on one sheet that moves with its content.
  const rideBox=make('div','ride'), rideSheet=make('div','sheet');
  rideBox.append(rideSheet);
  let rideWas=null, riders=false, seatedFrom=-1, seatedTo=-1;
  const loose=[];
  // Puts the targets that ride on the sheet, in their order. True when every target must be placed again.
  let span=[-1,-1,0];
  function placeRide(nodes,before) {
    const ride=model.ride;
    const moved=!before||!model.changed||model.changed.some(i=>!!nodes[i].ride!==!!before[i].ride);
    if (moved) {
      span=[-1,-1,0];
      if (ride) for (let i=1;i<nodes.length;i++) if (nodes[i].ride) { if (span[0]<0) span[0]=i; span[1]=i; span[2]++; }
    }
    const [first,last,count]=ride?span:[-1,-1,0];
    // The sheet keeps the stacking order only while its targets are neighbours.
    const together=first>0&&count===last-first+1;
    const again=together!==riders;
    riders=together;
    const from=together?first:-1, to=together?last:-1;
    if (from!==seatedFrom||to!==seatedTo) {
      seatedFrom=from; seatedTo=to;
      // Controls are laid out in index order, with the sheet where its targets belong.
      let at=labels;
      for (let i=1;i<controls.length;i++) {
        const el=controls[i];
        if (!el||nodes[i].parent>=0) continue;
        if (together&&i===first) {
          if (at.nextSibling!==rideBox) at.after(rideBox);
          at=rideBox;
        }
        if (together&&i>=first&&i<=last) {
          const prev=i===first?null:controls[i-1];
          const want=prev?prev.nextSibling:rideSheet.firstChild;
          if (want!==el) rideSheet.insertBefore(el,want);
          continue;
        }
        if (at.nextSibling!==el) at.after(el);
        at=el;
      }
      if (!together) rideBox.remove();
    }
    loose.length=0;
    if (ride&&!together) for (let i=first;i>0&&i<=last;i++) if (nodes[i].ride) loose.push(i);
    if (together) {
      const [x,y,w,h,ox,oy]=ride;
      if (!rideWas||rideWas[0]!==x||rideWas[1]!==y||rideWas[2]!==w||rideWas[3]!==h)
        Object.assign(rideBox.style,{transform:`translate(${x}px,${y}px)`,width:px(w),height:px(h)});
      if (!rideWas||rideWas[0]-rideWas[4]!==x-ox||rideWas[1]-rideWas[5]!==y-oy)
        rideSheet.style.transform=`translate(${ox-x}px,${oy-y}px)`;
      rideWas=ride;
    }
    return again;
  }
  // Targets of a sheet sit in its content. True when every target must be placed again.
  let seated=false, under=null;
  function placeSheet(nodes,before) {
    const next=nodes[0].canvas.frame.sheet;
    if (!next) {
      if (!seated) return false;
      seated=false;
      sheet.hide();
      updateWords([], [0,0,0,0]);
      wordList=null;
      let at=labels;
      for (let i=1;i<controls.length;i++) {
        const el=controls[i];
        if (!el||nodes[i].parent>=0) continue;
        el.rider=false;
        if (at.nextSibling!==el) at.after(el);
        at=el;
      }
      sheet.box.remove();
      guard(true);
      seatedFrom=seatedTo=-1; riders=false; rideWas=null;
      return true;
    }
    const entered=!seated;
    if (entered) {
      seated=true;
      touch?.stop();
      guard(false);
      // Below the targets that come after it, above the surface of the page.
      under=nodes[1]?.min===1&&controls[1]?controls[1]:labels;
      if (rideBox.isConnected) rideBox.remove();
      under.after(sheet.box);
      riders=false; seatedFrom=seatedTo=-1; rideWas=null; loose.length=0;
    }
    sheet.show(next);
    updateWords(next.labels,next.at);
    const list=entered||!before||!model.changed?null:model.changed;
    if (list&&!list.some(i=>!!nodes[i].ride!==!!before[i].ride)) return false;
    // Walk backwards so each target goes before the next one of its parent.
    let inner=null, outer=null;
    for (let i=controls.length-1;i>0;i--) {
      const el=controls[i];
      if (!el||nodes[i].parent>=0) continue;
      if (nodes[i].ride) {
        el.rider=true;
        if (el.parentNode!==sheet.targets||el.nextSibling!==inner) sheet.targets.insertBefore(el,inner);
        inner=el;
      } else {
        el.rider=false;
        const want=el===under?sheet.box:outer;
        if (el.parentNode!==view||el.nextSibling!==want) view.insertBefore(el,want);
        outer=el;
      }
    }
    return entered;
  }
  function seat(el,c) {
    const away=c.ride&&!riders;
    el.dx=away?model.ride[4]:0;
    el.dy=away?model.ride[5]:0;
  }
  // Moving a focused field blurs it, and the frame that follows waits for this one.
  let drawing=false, queued=null;
  function render(next) {
    if (drawing) { queued=next; return; }
    drawing=true;
    try {
      draw(next);
      while (queued&&!disposed) { const later=queued; queued=null; draw(later); }
    } finally { drawing=false; queued=null; }
  }
  function draw(next) {
    const previous=synced?model:null;
    model=next;
    synced=true;
    if (onSignals) onSignals({...model.signals});
    bridge?.observe(model);
    animateScenes();
    if (composed) {
      updateLabels(model.nodes[0].canvas.frame);
      schedule();
    }
    if (!previous||previous.width!==model.width||previous.height!==model.height) {
      view.style.width=px(model.width);
      view.style.height=px(model.height);
    }
    let reseat=sheet?placeSheet(model.nodes,previous&&previous.nodes===shownNodes?previous.nodes:null):false;
    if (!seated) reseat=(composed&&placeRide(model.nodes,previous&&previous.nodes===shownNodes&&!!previous.ride===!!model.ride?previous.nodes:null))||reseat;
    // Only the controls the runtime changed need a look, unless frames were skipped.
    const only=composed&&previous&&!glass&&!reseat&&next.changed&&previous.nodes===shownNodes?next.changed:null;
    shownNodes=next.nodes;
    const count=only?only.length:model.nodes.length;
    for (let k=0;k<count;k++) {
      const i=only?only[k]:k;
      const c=model.nodes[i];
      const el=controls[i];
      const prev=previous?.nodes[i];
      if (el?.target&&!seated) seat(el,c);
      else if (el?.target) el.dx=el.dy=0;
      if (composed&&prev===c&&c.kind!==64) {
        if (reseat&&(el?.target||el?.slides)&&!el.hidden) moveTarget(el,c);
        continue;
      }
      if (composed&&prev&&el?.slides&&prev.text===c.text&&prev.color===c.color&&prev.accessibility?.name===c.accessibility?.name&&
          prev.accessibility?.disabled===c.accessibility?.disabled&&prev.accessibility?.role===c.accessibility?.role) {
        const hidden=c.w<=1&&c.h<=1;
        if (el.hidden!==hidden) el.hidden=hidden;
        if (!hidden) moveTarget(el,c);
        continue;
      }
      if (composed&&prev&&c.kind===71&&prev.min===c.min&&prev.max===c.max&&prev.value===c.value&&
          (prev.accessibility===c.accessibility||
          prev.accessibility?.name===c.accessibility?.name&&prev.accessibility?.value===c.accessibility?.value&&
          prev.accessibility?.role===c.accessibility?.role&&
          prev.accessibility?.min===c.accessibility?.min&&prev.accessibility?.max===c.accessibility?.max&&
          prev.accessibility?.disabled===c.accessibility?.disabled&&
          prev.accessibility?.href===c.accessibility?.href)) {
        // A target that only moved keeps everything else.
        el.pointerModel=c;
        const hidden=c.w<=1&&c.h<=1;
        if (el.hidden!==hidden) el.hidden=hidden;
        if (!hidden) moveTarget(el,c);
        continue;
      }
      // The composed canvas only changes its frame while its box stays.
      if (composed&&i===0&&prev&&prev.x===c.x&&prev.y===c.y&&prev.w===c.w&&prev.h===c.h) continue;
      sync(el,c,send(i));
      if (composed&&el&&(c.kind===71||c.kind===5)) composedTarget(el,c,send(i));
      if (c.kind===64) {
        const key=[model.width,model.height,c.x,c.y,c.w,c.h,devicePixelRatio].join(',');
        if (el.dataset.geometry!==key) {
          tile(el,i);
          el.dataset.geometry=key;
        }
      }
    }
    for (const i of loose) {
      const el=controls[i];
      seat(el,model.nodes[i]);
      if (!el.hidden) moveTarget(el,model.nodes[i]);
    }
    // A frame of the page carries the next pose of its scenes.
    if (composed&&!standalone&&graphics&&next.layers.some(l=>l.scene?.moving&&inSight(l))) {
      const now=performance.now();
      if (now-sceneAt>=scenePace(now)) moveScenes(now,layers=>{model={...model,layers};});
    }
    paint();
  }
  try {
    initial.nodes.forEach((c,i)=>{
      const el=control(c,send(i));
      controls.push(el);
      if (el) {
        el.dataset.index=i;
        if (!documentFlow && c.parent<0 && c.kind===2) el.classList.add('painted');
        if (composed&&[2,5].includes(c.kind)) {
          el.classList.toggle('painted',c.accessibility?.role==='textbox');
          el.onfocus=()=>send(i)(11,'1');
          el.onblur=()=>send(i)(11,'0');
        }
        if (composed&&c.kind===5) {
          el.slides=true;
          el.classList.add('slides');
        }
        if (composed&&c.kind===71) {
          el.target=true;
          el.classList.add('target');
          composedTarget(el,c,send(i));
        }
        if (c.kind===64&&c.bold) {
          el.onpointermove=e=>tile(el,i,e.offsetX/el.clientWidth,e.offsetY/el.clientHeight);
          el.onpointerleave=()=>tile(el,i);
        }
        if (c.kind===90) el.firstChild.name=groupId+'-'+c.min;
        const previous=initial.nodes[i-1];
        if ([4,5,7,32].includes(c.kind) && previous?.kind===1)
          el.setAttribute('aria-label',previous.text);
        (c.parent<0?view:controls[c.parent]).append(el);
        if (c.canvas?.frame) view.append(labels);
      }
    });
    fonts.forEach(f=>document.fonts.add(f));
    if (initial.nodes.some(c=>c.scene||c.canvas))
      graphics=await createGraphics(gpu,module,initial.nodes,controls,painters,invalidate,initial.layers,()=>send(0)(13),
        deferScenes?error=>useFallback(error?.message||String(error)):null);
    if (sheet) graphics?.seat?.(sheet.scenes);
    root.replaceChildren(view);
    if (root.id==='app') document.title=initial.title;
    if (!viewport) root.style.width=px(initial.width);
    let laid='';
    // Frames stay unseen while the first reply of the bridge is awaited.
    let waiting=false;
    const show=next=>{ if (waiting) model=next; else render(next); };
    const layout=()=>{
      const w=viewport?Math.round(innerWidth):Math.round(root.clientWidth)||initial.width;
      const h=viewport?Math.round(innerHeight):initial.height;
      const key=w+','+h+','+ratio();
      // Mobile browsers repeat resize events while their toolbars move.
      if (key===laid) return;
      laid=key;
      density(ratio());
      show(resize(w,h));
    };
    const observer=new ResizeObserver(()=>{
      if (!viewport&&Math.max(initial.minWidth,Math.round(root.clientWidth))!==model.width) layout();
    });
    waiting=!!initial.bridge&&awaitReply>0;
    layout();
    observer.observe(root);
    window.addEventListener('resize',layout);
    let command=0;
    if (initial.bridge) {
      const take=call('bridge_take',[]);
      bridge=createBridge(initial.bridge,{
        take:()=>{
          const started=take();
          if (command) { started.request={...started.request,cmd:command}; command=0; }
          return started;
        },
        reply:call('bridge_reply',['string','string']),
        render:show,
        ...(fetcher?{fetcher}:{}),
      });
      const first=bridge.start();
      if (waiting) {
        await within(first,awaitReply);
        waiting=false;
        render(model);
      }
    }
    return {resize:(w,h)=>{ laid=''; render(resize(w,h)); },
      // Writes signals as a bridge reply would and may send a command after them.
      // Refused while a request is under way.
      set(values,cmd=0) {
        if (disposed||!bridge||model.signals[initial.bridge.cmd.replace(/_cmd$/,'_busy')]||model.signals[initial.bridge.cmd]) return false;
        show(call('bridge_reply',['string','string'])(JSON.stringify({state:values}),''));
        if (cmd>0) { command=cmd; bridge.start(); }
        return true;
      },
      // Scrolls the page to an offset in CSS pixels.
      scrollTo(y) {
        if (disposed||!composed) return;
        if (sheet?.active) { sheet.box.scrollTop=y; sheet.sync(); return; }
        const area=model.nodes[1];
        if (area?.min!==1) return;
        const x=Math.round(area.x+area.w/2), at=Math.round(area.y+area.h/2);
        // The runtime only moves by steps, so the offset is counted from the top.
        event(1,9,x+','+at+',-10000000,2');
        const {changed,...next}=event(1,9,x+','+at+','+Math.max(0,Math.round(y))+',2');
        render(next);
      },
      destroy(){
      disposed=true; observer.disconnect(); window.removeEventListener('resize',layout);
      view.querySelectorAll('video').forEach(video=>{video.pause();video.removeAttribute('src');video.load();});
      cleanup();
    }};
  } catch(error) {
    cleanup();
    throw error;
  }
  function cleanup() {
    disposed=true;
    touch?.stop();
    sheet?.destroy();
    bridge?.stop();
    cancelAnimationFrame(motion);
    clearTimeout(sceneWait);
    clearTimeout(settle);
    cancelAnimationFrame(tick);
    cancelAnimationFrame(raf);
    graphics?.destroy(); gpu?.destroy();
    fonts.forEach(f=>document.fonts.delete(f));
    view.remove();
  }
}
