// Same-origin API bridge declared by `mut name = bridge("/path", "signals")`.
const LIMIT = 256 * 1024;

export function bridgeUrl(path, origin) {
  if (!/^\/(?!\/)[A-Za-z0-9/_.-]{0,255}$/.test(path)) throw Error('Invalid MUI bridge path');
  const url = new URL(path, origin);
  if (url.origin !== origin) throw Error('MUI bridge must be same-origin');
  return url.href;
}

async function readBounded(response) {
  const reader = response.body?.getReader();
  if (!reader) return '';
  const parts = [];
  let length = 0;
  for (;;) {
    const {done, value} = await reader.read();
    if (done) break;
    length += value.length;
    if (length > LIMIT) { await reader.cancel(); throw Error('MUI bridge reply too large'); }
    parts.push(value);
  }
  return new TextDecoder().decode(await new Blob(parts).arrayBuffer()).replaceAll('\0', '');
}

// A reply to a user command may send the page on to an HTTPS address, such as a hosted checkout,
// or to another page of the same origin.
export function bridgeRedirect(body, origin = '') {
  let target;
  try { target = JSON.parse(body)?.redirect; } catch { return ''; }
  if (typeof target !== 'string' || target.length > 2048) return '';
  try {
    const url = new URL(target);
    if (url.username || url.password) return '';
    if (origin && url.origin === origin && (url.protocol === 'http:' || url.protocol === 'https:')) return url.href;
    return url.protocol === 'https:' ? url.href : '';
  } catch { return ''; }
}

export function createBridge(spec, {take, reply, render, fetcher = fetch, origin = location.origin, timeout = 30000, go = (to) => location.assign(to)}) {
  const url = bridgeUrl(spec.path, origin);
  let running = false, stopped = false, controller;
  async function run() {
    if (running || stopped) return;
    running = true;
    try {
      do {
        const started = take();
        controller = new AbortController();
        const timer = setTimeout(() => controller.abort(), timeout);
        // The request travels while the busy frame is drawn.
        let pending;
        try {
          pending = Promise.resolve(fetcher(url, {
            method: 'POST',
            credentials: 'same-origin',
            redirect: 'error',
            cache: 'no-store',
            headers: {'content-type': 'application/json', 'x-mui-bridge': '1'},
            body: JSON.stringify(started.request),
            signal: controller.signal,
          }));
        } catch (e) { pending = Promise.reject(e); }
        pending.catch(() => {});
        render(started);
        let body = '', error = '';
        try {
          const response = await pending;
          body = await readBounded(response);
          if (!response.ok) error = 'HTTP ' + response.status;
        } catch (e) {
          error = e?.name === 'AbortError' ? 'timeout' : 'network';
        } finally {
          clearTimeout(timer);
        }
        if (stopped) return;
        const next = reply(error ? '' : body, error);
        render(next);
        if (!error && started.request?.cmd) {
          const to = bridgeRedirect(body, origin);
          if (to) { stopped = true; go(to); return; }
        }
        if (!next.signals[spec.cmd]) break;
      } while (!stopped);
    } finally {
      running = false;
    }
  }
  return {
    start: run,
    observe(model) { if (model.signals[spec.cmd]) queueMicrotask(run); },
    stop() { stopped = true; controller?.abort(); },
  };
}
