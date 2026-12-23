// The same official parser used by mui-dev, compiled without a display server.
import { readFile } from 'node:fs/promises';
import { createInterface } from 'node:readline';
const binary = await readFile(new URL('./mui_document.wasm', import.meta.url));
const { instance: { exports: mui } } = await WebAssembly.instantiate(binary);
for await (const line of createInterface({input: process.stdin})) {
  const source = Buffer.from(JSON.parse(line), 'utf8');
  const start = mui.reserve(source.length);
  new Uint8Array(mui.memory.buffer, start, source.length).set(source);
  const size = mui.compile();
  const result = Buffer.from(mui.memory.buffer, mui.output(), size);
  process.stdout.write(result.toString('utf8') + '\n');
}
