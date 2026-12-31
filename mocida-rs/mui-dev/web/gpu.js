// One instanced quad per box. Geometry in MUI points, coverage in physical pixels.
const shader = /* wgsl */ `
struct Box {
    rect: vec4f, start: vec4f, end: vec4f, stroke: vec4f,
    style: vec4f, // mode, radius, inside stroke width, reserved
}
@group(0) @binding(0) var<uniform> viewport: vec4f;
@group(0) @binding(1) var<storage, read> boxes: array<Box>;
struct Out {
    @builtin(position) pos: vec4f,
    @location(0) uv: vec2f,
    @location(1) @interpolate(flat) id: u32,
}
@vertex fn vertex(@builtin(vertex_index) i: u32, @builtin(instance_index) id: u32) -> Out {
    let uv = array<vec2f, 6>(vec2f(0,0),vec2f(1,0),vec2f(0,1),
                             vec2f(0,1),vec2f(1,0),vec2f(1,1))[i];
    let r = boxes[id].rect;
    let p = (r.xy + uv * r.zw) / viewport.xy;
    return Out(vec4f(p * vec2f(2,-2) + vec2f(-1,1), 0, 1), uv, id);
}
@fragment fn fragment(input: Out) -> @location(0) vec4f {
    let box = boxes[input.id];
    let uv = input.uv;
    let size = box.rect.zw;
    let radius = min(box.style.y, 0.5 * min(size.x, size.y));
    let q = abs((uv - 0.5) * size) - 0.5 * size + radius;
    let d = length(max(q, vec2f(0))) + min(max(q.x, q.y), 0.0) - radius;
    let edge = clamp(0.5 - d * viewport.z, 0.0, 1.0);
    var t = 0.0;
    switch u32(box.style.x) {
        case 2u: { t = uv.y; }
        case 3u: { t = uv.x; }
        case 4u: { t = (uv.x + uv.y) * 0.5; }
        case 5u: { t = (1.0 - uv.x + uv.y) * 0.5; }
        case 6u: { t = min(1.0, 2.0 * length(uv - 0.5)); }
        case 7u: { t = 0.5 + atan2(uv.y - 0.5, uv.x - 0.5) / 6.28318530718; }
        default: {}
    }
    let fill = mix(box.start, box.end, t);
    let a = select(0.0, box.stroke.a * clamp(0.5 + (box.style.z + d) * viewport.z,
                   0.0, 1.0), box.style.z > 0.0);
    let base = fill.a * (1.0 - a);
    return vec4f(box.stroke.rgb * a + fill.rgb * base, a + base) * edge;
}`;

function rgba(argb) {
  return [argb >>> 16 & 255, argb >>> 8 & 255, argb & 255, argb >>> 24].map(x => x / 255);
}

// A GPU process that is starting or recovering may refuse the first request.
export async function requestAdapter(gpu = globalThis.navigator?.gpu, wait = 250) {
  if (!gpu) return null;
  const ask = async () => { try { return await gpu.requestAdapter(); } catch { return null; } };
  const first = await ask();
  if (first) return first;
  await new Promise(done => setTimeout(done, wait));
  return ask();
}

export async function createRenderer(canvas, onLost) {
  if (!isSecureContext) throw Error('O WebGPU precisa de um contexto seguro. Use HTTPS ou localhost.');
  if (!navigator.gpu) throw Error('Este navegador não oferece WebGPU. Use uma versão recente do Chrome, Edge, Firefox ou Safari (iOS e macOS 26 ou mais novo).');
  const adapter = await requestAdapter();
  if (!adapter) throw Error('O navegador não disponibilizou uma GPU para o WebGPU. Recarregue a página ou ative a aceleração gráfica do navegador e reinicie-o.');
  const device = await adapter.requestDevice();
  try {
    const context = canvas.getContext('webgpu');
    if (!context) throw Error('WebGPU canvas unavailable');
    const format = navigator.gpu.getPreferredCanvasFormat();
    const module = device.createShaderModule({ code: shader });
    const over = { srcFactor: 'one', dstFactor: 'one-minus-src-alpha', operation: 'add' };
    const pipeline = await device.createRenderPipelineAsync({
      layout: 'auto',
      vertex: { module, entryPoint: 'vertex' },
      fragment: { module, entryPoint: 'fragment', targets: [{ format, blend: {color: over, alpha: over} }] }
    });
    context.configure({ device, format, alphaMode: 'premultiplied' });
    const uniform = device.createBuffer({ size: 16, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    // 1024 native controls, up to two boxes per progress track.
    const storage = device.createBuffer({ size: 2048 * 80, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST });
    const group = device.createBindGroup({
      layout: pipeline.getBindGroupLayout(0),
      entries: [{binding: 0, resource: {buffer: uniform}}, {binding: 1, resource: {buffer: storage}}]
    });
    device.lost.then(info => { if (info.reason !== 'destroyed') onLost(info.message); });
    return {
      device, format, vendor:adapter.info?.vendor||'',
      destroy() { context.unconfigure(); device.destroy(); },
      draw(width, height, dark, boxes, background) {
        const limit = device.limits.maxTextureDimension2D;
        const scale = Math.min(devicePixelRatio, limit / width, limit / height,
                               Math.sqrt(16777216 / (width * height)));
        const w = Math.max(1, Math.floor(width * scale));
        const h = Math.max(1, Math.floor(height * scale));
        if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
        const data = new Float32Array(boxes.length * 20);
        boxes.forEach((b, i) => data.set([
          b.x, b.y, b.w, b.h, ...rgba(b.from), ...rgba(b.to), ...rgba(b.stroke),
          b.mode, b.radius, b.border, 0
        ], i * 20));
        device.queue.writeBuffer(uniform, 0, new Float32Array([width, height, scale, 0]));
        if (data.length) device.queue.writeBuffer(storage, 0, data);
        const encoder = device.createCommandEncoder();
        const pass = encoder.beginRenderPass({colorAttachments: [{
          view: context.getCurrentTexture().createView(),
          clearValue: background ? background.map(x=>x/255) : rgba(dark ? 0xff0f1723 : 0xfff5f7fa), loadOp: 'clear', storeOp: 'store'
        }]});
        pass.setPipeline(pipeline);
        pass.setBindGroup(0, group);
        if (boxes.length) pass.draw(6, boxes.length);
        pass.end();
        device.queue.submit([encoder.finish()]);
      }
    };
  } catch (error) {
    device.destroy();
    throw error;
  }
}
