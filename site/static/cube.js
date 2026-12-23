// The shape is the Minkowski sum of a cube and a sphere. Project its
// actual surface, including the rounded edge strips and corner octants.
const radius=.105, inner=1-radius;
const cuts=[-1,-.96,-inner,0,inner,.96,1];
const points=[],faces=[];
for(let axis=0;axis<3;axis++) for(const side of [-1,1]){
  const start=points.length, stride=cuts.length;
  for(const v of cuts) for(const u of cuts){
    const q=[];
    q[axis]=side;q[(axis+1)%3]=u;q[(axis+2)%3]=v;
    const center=q.map(x=>Math.max(-inner,Math.min(inner,x)));
    const d=q.map((x,i)=>x-center[i]),length=Math.hypot(...d);
    const normal=d.map(x=>x/length);
    points.push({p:center.map((x,i)=>x+radius*normal[i]),normal});
  }
  for(let i=0;i<stride-1;i++) for(let j=0;j<stride-1;j++){
    const a=start+i*stride+j,b=a+1,c=a+stride,d=c+1;
    faces.push(...(side>0?[[a,b,d],[a,d,c]]:[[a,d,b],[a,c,d]]));
  }
}
const byte=x=>Math.max(0,Math.min(255,Math.round(x)));
function project({p:[x,y,z],normal:[nx,ny,nz]},cos,sin,cp,sp){
  const X=cos*x-sin*z,Z=sin*x+cos*z;
  const Y=y*cp-Z*sp,depth=y*sp+Z*cp;
  const dx=cos*nx-sin*nz,dz=sin*nx+cos*nz;
  const dy=ny*cp-dz*sp, front=ny*sp+dz*cp;
  const size=86*12/(12-depth);
  const point=[200+X*size,203-Y*size];
  // Opposite lateral faces use the same enamel. The top blends the two
  // pigments in object space, so its reflection moves with the turn.
  const blend=nx*nx+ny*ny*(.5+.28*x-.22*z);
  const light=.84+.13*dy+.08*front+.06*y+.055*X;
  const gloss=105*Math.pow(Math.max(0,.29*dx+.64*dy+.71*front),20)
             +95*Math.pow(Math.max(0,-.53*dx+.56*dy+.635*front),24)
             +Math.max(0,1-front)**3*42;
  const channel=(a,b)=>byte((a+(b-a)*blend)*light+gloss);
  return [point,((channel(74,255)<<24)|(channel(111,53)<<16)|(channel(255,67)<<8)|255)>>>0];
}
export function logo(container,button){
  const motion=matchMedia('(prefers-reduced-motion: reduce)');
  let visible=true, manual=null, last=0, angle=Math.PI/4, redraw;
  const playing=()=>manual??!motion.matches;
  function update(){
    button=container.querySelector(".motion");
    last=0;
    button.dataset.playing=String(playing());
    button.setAttribute('aria-label',playing()?button.dataset.pause:button.dataset.play);
    redraw?.();
  }
  function paint(p){
    const now=performance.now(),animate=playing()&&visible&&!document.hidden;
    redraw=p.invalidate;
    if(last&&animate) angle=(angle+Math.min(60,now-last)*.00039)%(2*Math.PI);
    last=animate?now:0;
    const pitch=.50+.072*Math.sin(2*angle);
    const cos=Math.cos(angle),sin=Math.sin(angle),cp=Math.cos(pitch),sp=Math.sin(pitch);
    p.scale(p.width/400,p.height/400);
    const vertices=points.map(pt=>project(pt,cos,sin,cp,sp));
    for(const [i,j,k] of faces){
      const [a,ca]=vertices[i],[b,cb]=vertices[j],[c,cc]=vertices[k];
      if((b[0]-a[0])*(c[1]-a[1])<(b[1]-a[1])*(c[0]-a[0]))
        p.fillTriangle(a,b,c,ca,cb,cc);
    }
    if(animate) p.invalidate();
  }
  new IntersectionObserver(([entry])=>{visible=entry.isIntersecting;update()}).observe(container);
  motion.addEventListener('change',()=>{manual=null;update()});
  document.addEventListener('visibilitychange',update);
  update();
  return {paint,toggle(){manual=!playing();update()}};
}
