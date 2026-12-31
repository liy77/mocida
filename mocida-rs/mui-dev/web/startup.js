// Work that can begin before a document mounts: compiling the runtime,
// reading packed assets and finding the fonts a document declares.

// Compiles the WebAssembly once per page. `source` may be a Response or bytes
// that the page already asked for.
export function wasmCompiler(url, fetcher = (...a) => fetch(...a), wasm = globalThis.WebAssembly) {
  let compiled = null;
  async function compile(source) {
    const given = await source;
    if (given instanceof ArrayBuffer || ArrayBuffer.isView(given)) return wasm.compile(given);
    const response = given || await fetcher(url, {credentials: 'same-origin'});
    if (!response.ok) throw Error(url + ' HTTP ' + response.status);
    const type = (response.headers.get('content-type') || '').split(';')[0].trim();
    if (wasm.compileStreaming && type === 'application/wasm') return wasm.compileStreaming(response);
    return wasm.compile(await response.arrayBuffer());
  }
  return (source) => {
    if (!compiled) {
      compiled = compile(source);
      // A failed download may be tried again.
      compiled.catch(() => { compiled = null; });
    }
    return compiled;
  };
}

export const assetLimit = (path) => /\.wgsl$/i.test(path) ? 65536 : /\.glb$/i.test(path) ? 8388608 : 2097152;
export const ASSETS_LIMIT = 33554432;

const bytesOf = (data) => data instanceof Uint8Array ? data
  : ArrayBuffer.isView(data) ? new Uint8Array(data.buffer, data.byteOffset, data.byteLength)
  : data instanceof ArrayBuffer ? new Uint8Array(data) : null;

// Reads an asset pack: the length of a JSON index as four little-endian bytes,
// the index `[[path, length], ...]` and the files one after another.
export function readPack(data) {
  const bytes = bytesOf(data);
  if (!bytes || bytes.length < 4) throw Error('Invalid MUI asset pack');
  const size = new DataView(bytes.buffer, bytes.byteOffset, 4).getUint32(0, true);
  if (size > 1048576 || size > bytes.length - 4) throw Error('Invalid MUI asset pack');
  const index = JSON.parse(new TextDecoder().decode(bytes.subarray(4, 4 + size)));
  if (!Array.isArray(index)) throw Error('Invalid MUI asset pack');
  const files = new Map();
  let at = 4 + size;
  for (const entry of index) {
    const [path, length] = Array.isArray(entry) ? entry : [];
    if (typeof path !== 'string' || !Number.isInteger(length) || length < 0 || length > bytes.length - at)
      throw Error('Invalid MUI asset pack');
    files.set(path, bytes.subarray(at, at + length));
    at += length;
  }
  return files;
}

// A lookup over assets the page already holds: a Map, an object or a pack,
// directly or behind a promise. Missing files and failed packs give null.
export async function heldAssets(assets) {
  let files;
  try {
    files = await assets;
    if (files && bytesOf(files)) files = readPack(files);
  } catch (error) {
    console.warn('MocidaUI: fetching assets one by one', error);
    return () => null;
  }
  if (!files) return () => null;
  return (path) => bytesOf(files instanceof Map ? files.get(path) : Object.hasOwn(files, path) ? files[path] : null);
}

// Fonts named in the App block, so they load while the document mounts.
export function declaredFonts(source) {
  const end = source.search(/^\s*view\s/m);
  const head = end < 0 ? source.slice(0, 8192) : source.slice(0, end);
  return [...head.matchAll(/\bFontFace\(\s*"([^"\n]+)"\s*,\s*"([^"\n]+)"\s*\)/g)].map((m) => [m[1], m[2]]);
}

// Resolves when `work` ends or after `ms`, whichever comes first.
export function within(work, ms) {
  let timer;
  return Promise.race([Promise.resolve(work).catch(() => {}), new Promise((done) => { timer = setTimeout(done, ms); })])
    .finally(() => clearTimeout(timer));
}
