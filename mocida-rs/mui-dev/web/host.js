import createModule from './mui-web.js';
import {createRenderer} from './gpu.js';

import {createGraphics} from './graphics.js';
import {createBridge} from './bridge.js';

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

function pointer(el,initial,send) {
  let down=null,dragging=false,held=false,timer;
  const gesture=initial.kind===35;
  // Pooled composed targets change their accepted events between frames.
  const c={get value(){return (el.pointerModel||initial).value},get max(){return (el.pointerModel||initial).max},get min(){return (el.pointerModel||initial).min}};
  const accepts=n=>gesture?(c.value&(1<<(n-1))):((c.max||2)&(1<<n));
  const delta=e=>down?[Math.round(e.clientX-down.clientX),Math.round(e.clientY-down.clientY)]:[0,0];
  function emit(n,e,dir=0) {
    if (!accepts(n)||!el.isConnected) return;
    // Embedded views can be scaled to fit the available page width.
    const view=el.closest('.mui'),root=view.getBoundingClientRect();
    if(!root.width||!root.height)return;
    const xy=[Math.round((e.clientX-root.left)*view.offsetWidth/root.width),
              Math.round((e.clientY-root.top)*view.offsetHeight/root.height)];
    send(n,gesture?[...xy,...delta(e),dir].join(','):c.value?xy.join(','):'');
  }
  el.style.touchAction='none';
  el.onpointerenter=e=>emit(gesture?8:3,e);
  el.onpointerleave=e=>emit(gesture?9:4,e);
  el.onpointerdown=e=>{
    if (!e.isPrimary||e.button) return;
    down=e; el.setPointerCapture(e.pointerId);
    if (!gesture) emit(2,e);
    else if (accepts(3)) timer=setTimeout(()=>{held=true;emit(3,e);},c.min);
  };
  const direct=()=>el.dataset.action==='drag'||el.dataset.action==='slider';
  el.onpointermove=e=>{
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

function sync(el,c,send) {
  if (!el) return;
  place(el,c);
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
    el.onfocus=()=>send(11,'1');
    el.onblur=()=>send(11,'0');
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

export async function mount(root, source, {painters={},onSignals,documentFlow=false,viewport=false}={}) {
  if (source.includes('\0') || new TextEncoder().encode(source).length>512*1024)
    throw Error('Expected a UTF-8 MUI document up to 512 KiB without NUL bytes');
  // Pages gives all parts of the renderer one content revision.
  const module=await createModule({
    locateFile: file => new URL(file, import.meta.url).href + assetVersion
  });
  // After the first frame the runtime sends null for controls that did not change.
  let known;
  const call=(name,args)=>{
    const invoke=module.cwrap('mui_'+name,'string',args);
    return (...values)=>{
      const response=JSON.parse(invoke(...values));
      if (response.error) throw Error(response.error);
      if (response.nodes) {
        const nodes=response.nodes;
        for (let i=0;i<nodes.length;i++) if (nodes[i]===null) nodes[i]=known[i];
        known=nodes;
      }
      return response;
    };
  };
  const event=call('event',['number','number','string']);
  const resize=call('resize',['number','number']);
  const paths=call('resources',['string'])(source);
  module.FS.mkdirTree('/mui');
  let total=0;
  const base=new URL('.',document.baseURI).href;
  const assets=paths.map(path=>{
    const url=new URL(path,document.baseURI);
    if (url.origin!==location.origin||!url.href.startsWith(base))
      throw Error('Invalid MUI asset URL');
    return [path,url];
  });
  async function load([path,url]) {
    const res=await fetch(url,{redirect:'error'});
    if (!res.ok) throw Error(path+' HTTP '+res.status);
    const limit=/\.wgsl$/i.test(path)?65536:/\.glb$/i.test(path)?8388608:2097152;
    const reader=res.body.getReader(), parts=[];
    let length=0;
    while (true) {
      const {done,value}=await reader.read();
      if (done) break;
      length+=value.length; total+=value.length;
      if (length>limit||total>33554432) {await reader.cancel();throw Error('MUI asset too large');}
      parts.push(value);
    }
    const bytes=new Uint8Array(length);
    let at=0;
    for (const part of parts) { bytes.set(part,at); at+=part.length; }
    const file='/mui/'+path;
    module.FS.mkdirTree(file.slice(0,file.lastIndexOf('/')));
    module.FS.writeFile(file,bytes);
  }
  // Assets arrive together, a few at a time.
  let nextAsset=0;
  await Promise.all(Array.from({length:Math.min(8,assets.length)},async()=>{
    while (nextAsset<assets.length) await load(assets[nextAsset++]);
  }));
  const density=module.cwrap('mui_density',null,['number']);
  density(devicePixelRatio||1);
  const initial=call('mount',['string'])(source);
  const view=make('div',initial.dark?'mui dark':'mui');
  const fonts=await Promise.all(initial.fonts.map(async ([family,path])=>{
    const url=new URL(path,document.baseURI);
    if (url.origin!==location.origin||/[%?#\\]/.test(path)) throw Error('Invalid MUI font URL');
    return new FontFace(family,'url("'+url.href+'")').load();
  }));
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
  const canvas=make('canvas'), fallback=make('div','paint');
  canvas.setAttribute('aria-hidden','true');
  view.append(canvas,fallback);
  let model=initial, gpu, graphics, raf, disposed=false;
  const controls=[];
  const composed=initial.nodes[0]?.canvas?.frame;
  const labels=make('div');
  let tick,motion,paintedAt=-Infinity;
  if (composed) {
    labels.style.pointerEvents='none';
    if (initial.nodes[1]?.kind===71) {
      let fraction=0;
      view.onwheel=e=>{
        if(e.ctrlKey || !e.deltaY || model.nodes[1]?.min!==1) return;
        const b=view.getBoundingClientRect();
        if(!b.width || !b.height) return;
        e.preventDefault();
        const unit=e.deltaMode===1?16:e.deltaMode===2?model.height:model.height/b.height;
        // Precision trackpads can deliver a fraction of a point per event.
        fraction+=e.deltaY*unit;
        const delta=Math.trunc(fraction);
        fraction-=delta;
        if(delta) send(1)(9,[Math.round((e.clientX-b.left)*model.width/b.width),
          Math.round((e.clientY-b.top)*model.height/b.height),delta].join(','));
      };
    }
  }
  let lastLabels=[];
  function updateLabels(frame) {
    while (labels.childElementCount>frame.labels.length) labels.lastChild.remove();
    frame.labels.forEach(([text,x,y,size,argb,bold,w,h,align,cx,cy,cw,ch],i)=>{
      if(lastLabels[i]?.length===frame.labels[i].length &&
          lastLabels[i].every((v,k)=>v===frame.labels[i][k])) return;
      const span=labels.children[i]||labels.appendChild(make('span'));
      const line=span.firstChild||span.appendChild(make('span'));
      if (line.textContent!==text) line.textContent=text;
      const inset=align===undefined?'none':
        'inset('+[cy-y,x+w-cx-cw,y+h-cy-ch,cx-x].map(px).join(' ')+')';
      Object.assign(span.style,{position:'absolute',whiteSpace:'pre',left:px(x),top:px(y),
        fontSize:px(size),lineHeight:'1.25',fontWeight:bold?'600':'400',color:color(argb),
        width:w===undefined?'auto':px(w),height:h===undefined?'auto':px(h),
        display:align?'flex':'block',justifyContent:align===2?'center':'start',
        alignItems:'center',clipPath:inset});
      line.style.textBox=align?'trim-both cap alphabetic':'normal';
    });
    lastLabels=frame.labels;
  }
  const groupId=crypto.randomUUID?.() || Math.random().toString(36).slice(2);
  let backdrop='';
  function paint() {
    // Embedded documents let CSS lay out real form controls. Only custom
    // graphics need a GPU pass, with their own transparent presentation.
    if (documentFlow) { graphics?.draw(model); return; }
    // A composed frame covers the page, so its backdrop only follows the size.
    const key=composed?[model.width,model.height,model.dark,devicePixelRatio,!!gpu].join():'';
    if (!composed||key!==backdrop) {
      backdrop=key;
      const boxes=paintBoxes(model);
      if (gpu) gpu.draw(model.width,model.height,model.dark,boxes,initial.material?[0,0,0,0]:initial.background);
      else paintFallback(fallback,boxes);
    }
    graphics?.draw(model);
  }
  function invalidate() {
    if (!raf&&!disposed) raf=requestAnimationFrame(()=>{raf=0;graphics?.draw(model);});
  }
  function useFallback(reason) {
    if (disposed) return;
    graphics?.destroy();
    if (graphics) {
      graphics=null;
      const alert=make('div');
      alert.setAttribute('role','alert');
      alert.textContent='WebGPU indisponível. Recarregue para restaurar os gráficos.';
      root.before(alert);
    }
    console.warn('MocidaUI: using CSS fallback', reason);
    gpu?.destroy();
    gpu=null;
    canvas.hidden=true;
    view.dataset.renderer='css';
    paint();
  }
  try { gpu=await createRenderer(canvas,useFallback); view.dataset.renderer='webgpu'; view.dataset.adapter=gpu.vendor; }
  catch (error) {
    // A flat form can keep functioning in CSS. A 3D scene needs a device.
    if (initial.layers?.length || initial.nodes.some(c=>c.scene)) throw error;
    useFallback(error.message);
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
      const kind=model.nodes[i]?.min;
      if ((value===7&&[2,5,6].includes(kind))||(value===5&&[2,3,5,6,7,8].includes(kind))) {
        if (pendingMove&&(pendingMove[0]!==i||pendingMove[1]!==value)) flushMove();
        pendingMove=[i,value,text];
        if(!tick) tick=requestAnimationFrame(nextFrame);
        return;
      }
      flushMove();
    }
    // A wheel burst can update only the destination. Keep the animation
    // clock advancing even when a new wheel event precedes every refresh.
    if(composed&&i!==0&&value!==9) paintedAt=performance.now();
    const target=composed&&i!==0&&value===1?model.nodes[i]?.accessibility:null;
    if (target?.href&&!target.disabled) openLink(target.href);
    render(event(i,value,text));
  };
  function nextFrame(timestamp) {
    tick=0;
    if(disposed) return;
    if(pendingMove) {flushMove(); return;}
    if(!model.nodes[0].value) return;
    // Browsers dispatch pointer moves just before rAF. The pointer event
    // already advanced the clock and presented a frame in that interval.
    if(timestamp-paintedAt<5) tick=requestAnimationFrame(nextFrame);
    else send(0)(10);
  }
  function animateScenes() {
    if (motion||disposed) return;
    const scenes=model.nodes.some(n=>n.scene?.moving);
    if (!scenes&&!model.layers.some(l=>l.scene?.moving)) return;
    motion=requestAnimationFrame(()=>{
      motion=0;
      if (disposed) return;
      // Embedded scenes only move their own layer until the GPU hands it back.
      if (!composed||scenes) { send(0)(14); return; }
      const moved=event(0,14,'');
      if (moved.nodes.some((c,i)=>i>0&&c!==model.nodes[i])) { render(moved); return; }
      model=moved;
      graphics?.advance(model);
      animateScenes();
    });
  }
  let synced=false, bridge;
  function render(next) {
    const previous=synced?model:null;
    model=next;
    synced=true;
    if (onSignals) onSignals({...model.signals});
    bridge?.observe(model);
    animateScenes();
    if (composed) {
      updateLabels(model.nodes[0].canvas.frame);
      if (model.nodes[0].value&&!tick)
        tick=requestAnimationFrame(nextFrame);
    }
    if (!previous||previous.width!==model.width||previous.height!==model.height) {
      view.style.width=px(model.width);
      view.style.height=px(model.height);
    }
    model.nodes.forEach((c,i)=>{
      const el=controls[i];
      const prev=previous?.nodes[i];
      if (composed&&prev===c&&c.kind!==64) return;
      if (composed&&prev&&c.kind===71&&prev.min===c.min&&prev.max===c.max&&prev.value===c.value&&prev.x===c.x&&prev.y===c.y&&prev.w===c.w&&prev.h===c.h&&
          prev.accessibility?.name===c.accessibility?.name&&prev.accessibility?.value===c.accessibility?.value&&
          prev.accessibility?.min===c.accessibility?.min&&prev.accessibility?.max===c.accessibility?.max&&
          prev.accessibility?.disabled===c.accessibility?.disabled&&
          prev.accessibility?.href===c.accessibility?.href) return;
      sync(el,c,send(i));
      if (composed&&el&&(c.kind===71||c.kind===5)) composedTarget(el,c,send(i));
      if (c.kind===64) {
        const key=[model.width,model.height,c.x,c.y,c.w,c.h,devicePixelRatio].join(',');
        if (el.dataset.geometry!==key) {
          tile(el,i);
          el.dataset.geometry=key;
        }
      }
    });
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
        if (composed&&c.kind===71) composedTarget(el,c,send(i));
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
      graphics=await createGraphics(gpu,module,initial.nodes,controls,painters,invalidate,initial.layers,()=>send(0)(13));
    root.replaceChildren(view);
    if (root.id==='app') document.title=initial.title;
    if (!viewport) root.style.width=px(initial.width);
    const layout=()=>{
      density(devicePixelRatio||1);
      render(viewport?resize(Math.round(innerWidth),Math.round(innerHeight))
        :resize(Math.round(root.clientWidth)||initial.width,initial.height));
    };
    const observer=new ResizeObserver(()=>{
      if (!viewport&&Math.max(initial.minWidth,Math.round(root.clientWidth))!==model.width) layout();
    });
    layout();
    observer.observe(root);
    window.addEventListener('resize',layout);
    if (initial.bridge) {
      bridge=createBridge(initial.bridge,{
        take:call('bridge_take',[]),
        reply:call('bridge_reply',['string','string']),
        render,
      });
      bridge.start();
    }
    return {resize:(w,h)=>render(resize(w,h)), destroy(){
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
    bridge?.stop();
    cancelAnimationFrame(motion);
    cancelAnimationFrame(tick);
    cancelAnimationFrame(raf);
    graphics?.destroy(); gpu?.destroy();
    fonts.forEach(f=>document.fonts.delete(f));
    view.remove();
  }
}
