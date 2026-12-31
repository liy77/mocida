import assert from 'node:assert/strict';
import test from 'node:test';
import {wasmCompiler, readPack, heldAssets, assetLimit, declaredFonts, within} from '../../mocida-rs/mui-dev/web/startup.js';
import {warmGraphics, createGraphics} from '../../mocida-rs/mui-dev/web/graphics.js';

globalThis.GPUShaderStage ??= {VERTEX: 1, FRAGMENT: 2};

function pack(files) {
  const index = Buffer.from(JSON.stringify(files.map(([name, body]) => [name, body.length])));
  const head = Buffer.alloc(4);
  head.writeUInt32LE(index.length);
  return new Uint8Array(Buffer.concat([head, index, ...files.map(([, body]) => Buffer.from(body))]));
}

test('the runtime compiles once and a failed download may be retried', async () => {
  let asked = 0, streamed = 0;
  const wasm = {compile: async () => 'bytes', compileStreaming: async () => { streamed++; return 'stream'; }};
  const compile = wasmCompiler('/m.wasm', async () => ++asked === 1
    ? new Response('', {status: 503})
    : new Response(new Uint8Array(8), {headers: {'content-type': 'application/wasm'}}), wasm);
  await assert.rejects(compile(), /503/);
  const [a, b] = await Promise.all([compile(), compile()]);
  assert.equal(a, 'stream');
  assert.equal(b, 'stream');
  assert.equal(asked, 2);
  assert.equal(streamed, 1);
});

test('a runtime the page already holds is not fetched again', async () => {
  const wasm = {compile: async () => 'bytes', compileStreaming: async () => 'stream'};
  const never = () => assert.fail('fetched again');
  assert.equal(await wasmCompiler('/m.wasm', never, wasm)(new ArrayBuffer(8)), 'bytes');
  const plain = new Response(new Uint8Array(8), {headers: {'content-type': 'application/octet-stream'}});
  assert.equal(await wasmCompiler('/m.wasm', never, wasm)(Promise.resolve(plain)), 'bytes');
});

test('an asset pack gives back each file', () => {
  const files = readPack(pack([['a.png', [1, 2, 3]], ['b/c.glb', [4]], ['empty.wgsl', []]]));
  assert.deepEqual([...files.keys()], ['a.png', 'b/c.glb', 'empty.wgsl']);
  assert.deepEqual([...files.get('a.png')], [1, 2, 3]);
  assert.deepEqual([...files.get('b/c.glb')], [4]);
  assert.equal(files.get('empty.wgsl').length, 0);
});

test('damaged asset packs are refused', () => {
  const good = pack([['a.png', [1, 2, 3]]]);
  assert.throws(() => readPack(new Uint8Array(2)));
  assert.throws(() => readPack(good.subarray(0, good.length - 1)));
  assert.throws(() => readPack(new Uint8Array([255, 255, 255, 255, 0])));
  assert.throws(() => readPack(new Uint8Array([2, 0, 0, 0, 0x7b, 0x7d])));
});

test('held assets come from a pack, a map or an object', async () => {
  const one = new Uint8Array([7]);
  for (const held of [pack([['a.png', [7]]]).buffer, new Map([['a.png', one]]), Promise.resolve({'a.png': one.buffer})]) {
    const find = await heldAssets(held);
    assert.deepEqual([...find('a.png')], [7]);
    assert.equal(find('b.png'), null);
    assert.equal(find('toString'), null);
  }
  assert.equal((await heldAssets(null))('a.png'), null);
});

test('a failed pack leaves every asset to be fetched', async (t) => {
  t.mock.method(console, 'warn', () => {});
  assert.equal((await heldAssets(Promise.reject(Error('offline'))))('a.png'), null);
  assert.equal((await heldAssets(new Uint8Array(1)))('a.png'), null);
});

test('asset limits follow the kind of file', () => {
  assert.equal(assetLimit('a.wgsl'), 65536);
  assert.equal(assetLimit('a.GLB'), 8388608);
  assert.equal(assetLimit('a.png'), 2097152);
});

test('fonts are read from the App block only', () => {
  const source = 'App() {\n  fonts: [FontFace("Inter", "fonts/a.ttf"), FontFace("Pixel","fonts/b.ttf")]\n}\nview A() {\n Text("FontFace(\\"x\\", \\"y\\")")\n FontFace("no", "no.ttf")\n}';
  assert.deepEqual(declaredFonts(source), [['Inter', 'fonts/a.ttf'], ['Pixel', 'fonts/b.ttf']]);
});

test('waiting ends with the work or at the limit', async () => {
  let ended = false;
  await within(Promise.resolve().then(() => { ended = true; }), 5000);
  assert.ok(ended);
  await within(Promise.reject(Error('x')), 5000);
  await within(new Promise(() => {}), 5);
});

function fakeGpu(build = async () => ({})) {
  const made = [];
  const device = {
    createShaderModule: (d) => d, createPipelineLayout: (d) => d, createBindGroupLayout: (d) => d,
    createRenderPipelineAsync: (d) => { made.push(d); return build(d); },
  };
  return {gpu: {device, format: 'bgra8unorm'}, made};
}

test('pipelines compile once per device', async () => {
  const {gpu, made} = fakeGpu();
  await warmGraphics(gpu);
  assert.equal(made.length, 1);
  await warmGraphics(gpu, {scenes: true, passes: ['// custom']});
  assert.equal(made.length, 6);
  await warmGraphics(gpu, {scenes: true, passes: ['// custom']});
  assert.equal(made.length, 6);
  const other = fakeGpu();
  await warmGraphics(other.gpu);
  assert.equal(other.made.length, 1);
});

test('a pipeline that failed may be compiled again', async () => {
  let fail = true;
  const {gpu, made} = fakeGpu(async () => { if (fail) throw Error('no'); return {}; });
  assert.equal((await warmGraphics(gpu))[0].status, 'rejected');
  fail = false;
  assert.equal((await warmGraphics(gpu))[0].status, 'fulfilled');
  assert.equal(made.length, 2);
});

test('deferred scenes do not hold the first frame and report failures', async () => {
  let refuse;
  const {gpu} = fakeGpu(() => new Promise((_, reject) => { refuse = reject; }));
  const layers = [{scene: {effects: {post: false}}}];
  const heard = new Promise((done) => {
    createGraphics(gpu, {}, [], [], {}, () => {}, layers, () => {}, done).then((g) => {
      assert.equal(typeof g.draw, 'function');
      refuse(Error('broken shader'));
    }, done);
  });
  assert.equal((await heard).message, 'broken shader');
});
