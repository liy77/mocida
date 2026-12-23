// Registered by the example host. Applications supply their own painters to mount().
export function studioMeter(p,{heading=0}) {
  const w=p.width, x=w/2+heading*(w-48)/60;
  p.fillRect(0,0,w,p.height,0x182638ff);
  p.line(24,44,w-24,44,2,0x68819cff);
  for (let i=0;i<=30;i++) {
    const h=i%5===0?12:5;
    p.fillRect(23+i*(w-48)/30,44-h,2,h,0x99b1caff);
  }
  p.fillCircle(x,44,6,0x4be2bdff);
  p.fillPolygon([[x-5,58],[x+5,58],[x,52]],0x4be2bdff);
  p.drawText('AZIMUTE','Segoe UI',12,22,7,0xc7d6ebff);
}

// A transparent Canvas over Scene3D. Its ruler follows the same glass signal.
export function lagoonGrid(p,{blur=0}) {
  const w=p.width,h=p.height;
  for (let j=0;j<9;j++) {
    const y=h/2+(j-4)*34, len=j%4===0?16:7;
    p.fillRect(28,y,len,1,0x8ec4d899);
    p.fillRect(w-28-len,y,len,1,0x8ec4d899);
  }
  for (let i=0;i<=24;i++) {
    const size=i%6===0?12:6;
    p.fillRect(w-174+i*6,h-32-size,2,size,i<=blur?0x81f3d6ff:0x63859dff);
  }
  p.fillCircle(w-174+blur*6,h-24,3,0x81f3d6ff);
}
