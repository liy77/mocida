// A Canvas command stream in logical coordinates with packed 0xRRGGBBAA.
// Vector geometry goes straight to the GPU. Only glyph masks use a 2D atlas.
function triangles(input,emit) {
  const pts=input.filter(([x,y],i)=>!i||x!==input[i-1][0]||y!==input[i-1][1]);
  if (pts.length<3) return;
  if (pts.length>2048) throw RangeError('Canvas polygon exceeds 2048 points');
  if (pts[0][0]===pts.at(-1)[0]&&pts[0][1]===pts.at(-1)[1]) pts.pop();
  const cross=([x,y],[u,v],[a,b])=>(u-x)*(b-y)-(v-y)*(a-x);
  if (pts.reduce((area,p,i)=>area+cross([0,0],pts.at(i-1),p),0)<0) pts.reverse();
  // Ear clipping allows concave paths including the active TabBarCanvas tab.
  while (pts.length>=3) {
    let ear=-1;
    for (let i=0;i<pts.length;i++) {
      const a=pts.at(i-1),b=pts[i],c=pts[(i+1)%pts.length];
      const turn=cross(a,b,c);
      if (Math.abs(turn)<1e-7) {ear=i;break;}
      if (turn<0||pts.some(p=>p!==a&&p!==b&&p!==c&&
        cross(a,b,p)>=0&&cross(b,c,p)>=0&&cross(c,a,p)>=0)) continue;
      emit(a,b,c); ear=i; break;
    }
    if (ear<0) throw Error('Canvas requires a simple polygon');
    pts.splice(ear,1);
  }
}

export function paintCanvas(node,painter,signals,invalidate,fallback) {
  const {w:width,h:height}=node;
  const vertices=[];
  let path=[],atlas,top=2;
  let matrix=new DOMMatrix(),clip=[0,0,width,height];
  const stack=[],batches=[];
  function transform(x,y) {
    const {a,b,c,d,e,f}=matrix;
    return [x*a+y*c+e,x*b+y*d+f];
  }
  function setTransform(next) {
    matrix=next;
    if (ctx) {
      ctx.setTransform(fallback.width/width,0,0,fallback.height/height,0,0);
      ctx.transform(matrix.a,matrix.b,matrix.c,matrix.d,matrix.e,matrix.f);
    }
  }
  function clipRect(x,y,w,h) {
    if (matrix.b||matrix.c) throw Error('Canvas clipRect requires axis-aligned coordinates');
    const [a,b]=transform(x,y),[c,d]=transform(x+w,y+h);
    clip=[Math.max(clip[0],Math.min(a,c)),Math.max(clip[1],Math.min(b,d)),
          Math.min(clip[2],Math.max(a,c)),Math.min(clip[3],Math.max(b,d))];
    if (ctx) {ctx.beginPath(); ctx.rect(x,y,w,h); ctx.clip();}
  }
  const ctx=fallback?.getContext('2d');
  if (ctx) {
    const scale=Math.min(devicePixelRatio,4096/width,4096/height);
    fallback.width=Math.ceil(width*scale); fallback.height=Math.ceil(height*scale);
    ctx.scale(scale,scale);
  }
  function ink(color) {
    if (ctx) ctx.fillStyle='#'+(color>>>0).toString(16).padStart(8,'0');
    return [color>>>24,color>>>16&255,color>>>8&255,color&255].map(c=>c/255);
  }
  function vertex([x,y],rgba,u=0,v=0) {
    if (!Number.isFinite(x+y)||vertices.length>=8*250000) throw RangeError('Invalid Canvas geometry');
    if (batches.at(-1)?.clip!==clip) batches.push({first:vertices.length/8,count:0,clip});
    batches.at(-1).count++;
    vertices.push(...transform(x,y),...rgba,u,v);
  }
  // Interpolated, packed RGBA at each vertex. Canvas2D uses a linear
  // gradient along the highest-contrast edge when WebGPU is unavailable.
  function fillTriangle(a,b,c,ca,cb,cc) {
    if (!ctx) {
      vertex(a,ink(ca)); vertex(b,ink(cb)); vertex(c,ink(cc));
      return;
    }
    const points=[a,b,c], colors=[ca,cb,cc];
    const delta=(x,y)=>[8,16,24].reduce((s,n)=>s+((x>>>n&255)-(y>>>n&255))**2,0);
    const d=colors.map((col,i)=>delta(col,colors[(i+1)%3]));
    const i=d.indexOf(Math.max(...d)), j=(i+1)%3;
    const gradient=ctx.createLinearGradient(...points[i],...points[j]);
    for (const [t,k] of [[0,i],[1,j]])
      gradient.addColorStop(t,'#'+(colors[k]>>>0).toString(16).padStart(8,'0'));
    ctx.beginPath();ctx.moveTo(...a);ctx.lineTo(...b);ctx.lineTo(...c);ctx.closePath();
    ctx.fillStyle=gradient;ctx.fill();
    // Seal antialiasing gaps between adjacent opaque triangles.
    if ((ca&cb&cc&255)===255) {
      ctx.strokeStyle=gradient;ctx.lineJoin='round';ctx.lineWidth=.8;ctx.stroke();
    }
  }
  function fillPolygon(points,color) {
    if (points.length<3) return;
    const rgba=ink(color);
    if (ctx) {
      ctx.beginPath();
      for (const [x,y] of points) ctx.lineTo(x,y);
      ctx.closePath(); ctx.fill();
    } else triangles(points,(a,b,c)=>{vertex(a,rgba);vertex(b,rgba);vertex(c,rgba);});
  }
  const fillRect=(x,y,w,h,c)=>fillPolygon([[x,y],[x+w,y],[x+w,y+h],[x,y+h]],c);
  function line(x,y,u,v,weight,color) {
    const k=weight/(2*Math.hypot(u-x,v-y));
    if (!Number.isFinite(k)) return;
    const a=(v-y)*k,b=(x-u)*k;
    fillPolygon([[x+a,y+b],[u+a,v+b],[u-a,v-b],[x-a,y-b]],color);
  }
  function arc(x,y,r,start,end) {
    const n=Math.max(3,Math.min(256,Math.ceil(Math.abs(end-start)*Math.sqrt(r))));
    for (let i=0;i<=n;i++) {
      const a=start+(end-start)*i/n;
      path.push([x+r*Math.cos(a),y+r*Math.sin(a)]);
    }
  }
  function curve(...points) {
    const start=path.at(-1);
    if (!start) throw Error('Canvas curve needs moveTo');
    for (let i=1;i<=24;i++) {
      let row=[start,...points];
      while (row.length>1) row=row.slice(1).map((p,j)=>p.map((v,k)=>row[j][k]+(v-row[j][k])*i/24));
      path.push(row[0]);
    }
  }
  function ensureAtlas() {
    if (!atlas) {
      atlas=new OffscreenCanvas(1024,1024).getContext('2d',{willReadFrequently:true});
      atlas.fillStyle='white'; atlas.fillRect(0,0,2,2);
    }
  }
  function sprite(x,y,w,h,rgba) {
    for (const [a,b] of [[0,0],[w,0],[0,h],[0,h],[w,0],[w,h]])
      vertex([x+a,y+b],rgba,a/1024,(top+b)/1024);
    top+=h+1;
  }
  // Match the native software compositor's top-left 0xFFRRGGBB format.
  function drawPixels(words,w,h,x=0,y=0) {
    if (!Number.isInteger(w)||!Number.isInteger(h)||w<1||h<1||
        words.length!==w*h||w>1024||top+h>1024) throw RangeError('Invalid Canvas pixels');
    const pixels=new ImageData(w,h);
    for (let i=0;i<words.length;i++) {
      const c=words[i];
      pixels.data.set([c>>>16&255,c>>>8&255,c&255,255],i*4);
    }
    ensureAtlas();
    atlas.putImageData(pixels,0,top);
    if (ctx) ctx.drawImage(atlas.canvas,0,top,w,h,x,y,w,h);
    else sprite(x,y,w,h,[1,1,1,1]);
  }
  function drawText(text,family,size,x,y,color) {
    if (!ctx) ensureAtlas();
    const pen=ctx||atlas, rgba=ink(color);
    pen.font=size+'px "'+family+'", sans-serif';
    pen.textBaseline='top';
    if (ctx) {pen.fillText(text,x,y);return;}
    const w=Math.ceil(pen.measureText(text).width)+4,h=Math.ceil(size*1.45)+2;
    if (w>1024||top+h>1024) throw RangeError('Canvas glyph atlas full');
    pen.fillText(text,2,top+1);
    sprite(x-2,y-1,w,h,rgba);
  }
  const api={width,height,invalidate,fillTriangle,fillPolygon,fillRect,drawText,drawPixels,line,clipRect,
    save(){stack.push({matrix,clip});ctx?.save();},
    restore(){if(stack.length) {({matrix,clip}=stack.pop());ctx?.restore();}},
    translate(x,y){setTransform(matrix.translate(x,y));},
    scale(x,y=x){setTransform(matrix.scale(x,y));},
    rotate(radians){setTransform(matrix.rotate(radians*180/Math.PI));},
    resetTransform(){setTransform(new DOMMatrix());},
    strokeRect(x,y,w,h,weight,c) {
      line(x,y,x+w,y,weight,c);line(x+w,y,x+w,y+h,weight,c);
      line(x+w,y+h,x,y+h,weight,c);line(x,y+h,x,y,weight,c);
    },
    fillCircle(x,y,r,c) {
      const prev=path;
      path=[]; arc(x,y,r,0,2*Math.PI); path.pop(); fillPolygon(path,c); path=prev;
    },
    beginPath(){path=[];},moveTo(x,y){path=[[x,y]];},lineTo(x,y){path.push([x,y]);},
    closePath(){if (path.length) path.push(path[0]);},arc,
    quadraticCurveTo(a,b,x,y){curve([a,b],[x,y]);},
    bezierCurveTo(a,b,c,d,x,y){curve([a,b],[c,d],[x,y]);},
    fill(color){fillPolygon(path,color);},
    stroke(weight,color){for (let i=1;i<path.length;i++) line(...path[i-1],...path[i],weight,color);}
  };
  // Let a layered painter supply its premultiplied bitmap sequence on
  // browsers without WebGPU, using the same logical coordinates and clip.
  if (ctx) api.drawImage=(...args)=>ctx.drawImage(...args);
  if (painter) {
    if (painter(api,Object.freeze(signals))===false) throw Error('Canvas paint failed: '+node.canvas.id);
  } else for (const [op,...args] of node.canvas.commands) api[op](...args);
  return {data:new Float32Array(vertices),batches,glyphs:atlas?.getImageData(0,0,1024,Math.min(1024,top))};
}
