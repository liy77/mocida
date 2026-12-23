@group(0) @binding(0) var<uniform> rows: array<vec4f,4>;
struct Out {
  @builtin(position) pos: vec4f,
  @location(0) shade: vec3f,
  @location(1) uv: vec2f,
}
@vertex fn vert(@location(0) xyz:vec3f, @location(1) rgb:vec3f, @location(2) uv:vec2f) -> Out {
  let p=vec4f(xyz,1);
  let clip=vec4f(dot(rows[0],p),-dot(rows[1],p),dot(rows[2],p),dot(rows[3],p));
  return Out(clip, rgb, xyz.xy*.020);
}
@fragment fn frag(i:Out)->@location(0) vec4f {
  let uv=i.uv;
  let wave=sin(uv.y*2.8 + sin(uv.x*2.3)*0.7 + uv.x*.25);
  let rim=pow(max(0.,wave),12.);
  let shade=i.shade*(.81+.16*wave)+vec3f(.28,.27,.19)*rim;
  return vec4f(shade,1);
}
