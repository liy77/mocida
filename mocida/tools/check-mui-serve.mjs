import assert from 'node:assert/strict';
import test from 'node:test';
import http from 'node:http';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {accessRules, createGateway, downstreamHeaders, networkAddresses, parseOptions, proxyHandler, staticHandler, tunnelAddress, upstreamHeaders} from './mui-serve.mjs';

function call(port, {path: target = '/', method = 'GET', headers = {}, body, host = '127.0.0.1'} = {}) {
  return new Promise((resolve, reject) => {
    const req = http.request({host, port, path: target, method, headers, agent: false}, (res) => {
      let text = '';
      res.on('data', (d) => { text += d; });
      res.on('end', () => resolve({status: res.statusCode, headers: res.headers, text}));
    });
    req.on('error', reject);
    req.end(body);
  });
}

async function serve(argv, handler = (req, res, client) => res.end(JSON.stringify({...client, cookie: req.headers.cookie || ''}))) {
  const fake = {inner: 0, stopped: false};
  const tunnel = async (inner, {emails}) => { Object.assign(fake, {inner, emails}); return {url: 'https://some-test.trycloudflare.com', stop: () => { fake.stopped = true; }}; };
  const gateway = createGateway({...parseOptions(argv), port: 0}, handler, {log: () => {}, tunnel});
  const urls = await gateway.start();
  return {gateway, urls, fake, port: Number(new URL(urls.local).port)};
}

test('options are validated', () => {
  const o = parseOptions(['--allow', 'lan,203.0.113.7', '--deny=192.168.1.9', '--port', '9000', '--tunnel-email', 'a@b.dev']);
  assert.deepEqual([o.allow, o.deny, o.port, o.tunnel], [['lan', '203.0.113.7'], ['192.168.1.9'], 9000, true]);
  assert.deepEqual(parseOptions(['--allow', 'none']).allow, []);
  for (const bad of [['--allow'], ['--allow', 'everyone'], ['--allow', '10.0.0.0/40'], ['--allow', 'none,lan'], ['--port', '0'],
    ['--allow-host', 'a/b'], ['--tunnel-email', 'nope'], ['--tunnel-open', '--tunnel-email', 'a@b.dev'], ['--tunnel-link', 'x'], ['--what']]) {
    assert.throws(() => parseOptions(bad), bad.join(' '));
  }
});

test('only this computer is allowed by default', () => {
  const closed = accessRules(parseOptions([]));
  assert.equal(closed.shared, false);
  assert.ok(closed.allows('127.0.0.1') && closed.allows('::1') && closed.allows('::ffff:127.0.0.1'));
  assert.ok(!closed.allows('192.168.1.5') && !closed.allows(''));
  const lan = accessRules(parseOptions(['--allow', 'lan', '--deny', '192.168.1.9']));
  assert.ok(lan.allows('192.168.1.5') && lan.allows('::ffff:10.0.0.2'));
  assert.ok(!lan.allows('192.168.1.9') && !lan.allows('8.8.8.8') && !lan.allows('100.64.0.1'));
  assert.ok(accessRules(parseOptions(['--allow', 'tailscale'])).allows('100.100.1.1'));
  assert.ok(accessRules(parseOptions(['--allow', 'any'])).allows('8.8.8.8'));
});

test('direct requests need a known host and origin', async () => {
  const {gateway, port} = await serve([]);
  try {
    assert.equal(JSON.parse((await call(port)).text).via, 'local');
    assert.equal((await call(port, {headers: {host: `localhost:${port}`}})).status, 200);
    assert.equal((await call(port, {headers: {host: 'evil.test'}})).status, 421);
    assert.equal((await call(port, {headers: {'cf-connecting-ip': '8.8.8.8'}})).status, 403);
    assert.equal((await call(port, {method: 'POST', headers: {origin: 'https://evil.test'}})).status, 403);
    assert.equal((await call(port, {method: 'POST', headers: {origin: `http://127.0.0.1:${port}`}})).status, 200);
  } finally { gateway.close(); }
});

test('network peers follow --allow', {skip: !networkAddresses().length}, async () => {
  const host = networkAddresses()[0];
  const open = await serve(['--allow', host]);
  try {
    assert.equal(JSON.parse((await call(open.port, {host})).text).via, 'network');
    assert.equal((await call(open.port, {host, headers: {host: `127.0.0.1:${open.port}`}})).status, 421);
  } finally { open.gateway.close(); }
  const shut = await serve(['--allow', '203.0.113.1']);
  try { await assert.rejects(call(shut.port, {host})); } finally { shut.gateway.close(); }
});

test('the tunnel requires its access key', async () => {
  const {gateway, urls, fake} = await serve(['--tunnel', '--deny', '198.51.100.0/24']);
  const headers = {host: 'some-test.trycloudflare.com', 'cf-connecting-ip': '203.0.113.5'};
  try {
    const link = new URL(urls.tunnel);
    assert.equal((await call(fake.inner, {headers})).status, 401);
    assert.equal((await call(fake.inner, {headers: {...headers, host: 'other.test'}})).status, 421);
    assert.equal((await call(fake.inner, {headers: {...headers, 'cf-connecting-ip': '198.51.100.4'}})).status, 403);
    assert.equal((await call(fake.inner, {headers, path: '/__mui/access?key=wrong'})).status, 401);
    const entered = await call(fake.inner, {headers, path: link.pathname + link.search});
    assert.equal(entered.status, 303);
    const cookie = entered.headers['set-cookie'][0].split(';')[0];
    const seen = JSON.parse((await call(fake.inner, {headers: {...headers, cookie: `a=1; ${cookie}`}})).text);
    assert.deepEqual([seen.via, seen.origin, seen.cookie], ['tunnel', 'https://some-test.trycloudflare.com', 'a=1']);
    assert.equal((await call(fake.inner, {headers: {...headers, 'x-mui-access': link.searchParams.get('key')}})).status, 200);
    const posted = await call(fake.inner, {headers, method: 'POST', path: '/__mui/access', body: `key=${link.searchParams.get('key')}`});
    assert.equal(posted.status, 303);
    for (let i = 0; i < 10; i++) await call(fake.inner, {headers, path: '/__mui/access?key=wrong'});
    assert.equal((await call(fake.inner, {headers, path: link.pathname + link.search})).status, 429);
  } finally { gateway.close(); }
  assert.ok(fake.stopped);
});

test('tunnel devices wait for approval on this computer', async () => {
  assert.throws(() => parseOptions(['--tunnel-approve', '--tunnel-open']));
  const {gateway, urls, fake, port} = await serve(['--tunnel-approve']);
  const headers = {host: 'some-test.trycloudflare.com', 'cf-connecting-ip': '203.0.113.5'};
  const visit = (o = {}) => call(fake.inner, {...o, headers: {...headers, ...o.headers}});
  const decide = (id, act, origin = urls.local) => call(port, {method: 'POST', path: '/__mui/devices', headers: {origin}, body: `id=${id}&do=${act}`});
  try {
    assert.equal(urls.tunnel, 'https://some-test.trycloudflare.com');
    assert.equal((await visit()).status, 401);
    assert.equal((await visit({method: 'POST', path: '/api'})).status, 401);
    assert.equal((await visit({method: 'POST', path: '/__mui/access', headers: {origin: 'https://evil.test'}})).status, 403);
    const asked = await visit({method: 'POST', path: '/__mui/access', headers: {origin: urls.tunnel}});
    const cookie = asked.headers['set-cookie'][0].split(';')[0];
    const code = /class="code">(\d{4})</.exec((await visit({headers: {cookie}})).text)[1];
    assert.equal((await visit({path: '/__mui/devices', headers: {cookie}})).status, 401);
    const panel = (await call(port, {path: '/__mui/devices'})).text;
    assert.ok(panel.includes(code) && !panel.includes(cookie.split('=')[1]));
    const id = /name="id" value="(\w+)"/.exec(panel)[1];
    assert.equal((await decide(id, 'approve', 'null')).status, 403);
    assert.equal((await decide(id, 'approve')).status, 303);
    assert.equal((await visit({path: '/__mui/access', headers: {cookie}})).headers.location, '/');
    const seen = JSON.parse((await visit({headers: {cookie}})).text);
    assert.deepEqual([seen.via, seen.cookie], ['tunnel', '']);
    await decide(id, 'deny');
    assert.equal((await visit({headers: {cookie}})).status, 401);
    for (let i = 0; i < 2; i++) assert.equal((await visit({method: 'POST', path: '/__mui/access'})).status, 303);
    assert.equal((await visit({method: 'POST', path: '/__mui/access'})).status, 429);
  } finally { gateway.close(); }
});

test('email protection and open tunnels skip the key', async () => {
  for (const argv of [['--tunnel-email', 'a@b.dev'], ['--tunnel-open']]) {
    const {gateway, urls, fake} = await serve(argv);
    try {
      assert.equal(urls.tunnel, 'https://some-test.trycloudflare.com');
      assert.equal((await call(fake.inner, {headers: {host: 'some-test.trycloudflare.com'}})).status, 200);
    } finally { gateway.close(); }
  }
  assert.equal(tunnelAddress('Post "https://api.trycloudflare.com/tunnel" | https://a-b-c.trycloudflare.com |'), 'https://a-b-c.trycloudflare.com');
});

test('upstream headers carry the upstream origin', async () => {
  const client = {origin: 'https://t.test'};
  const h = upstreamHeaders({headers: {host: 't.test', origin: 'https://t.test', 'x-forwarded-for': '1.2.3.4'}}, client, 'http://127.0.0.1:9');
  assert.deepEqual([h.host, h.origin, h['x-forwarded-for']], ['127.0.0.1:9', 'http://127.0.0.1:9', undefined]);
  const hidden = (site) => upstreamHeaders({headers: {origin: 'null', 'sec-fetch-site': site}}, client, 'http://127.0.0.1:9').origin;
  assert.deepEqual([hidden('same-origin'), hidden('cross-site')], ['http://127.0.0.1:9', 'null']);
  assert.deepEqual(downstreamHeaders({'set-cookie': ['a=1']}, client)['set-cookie'], ['a=1; Secure']);
  assert.throws(() => proxyHandler('http://example.com'));
  const up = http.createServer((req, res) => res.end(req.headers.origin));
  await new Promise((r) => up.listen(0, '127.0.0.1', r));
  const target = `http://127.0.0.1:${up.address().port}`;
  const {gateway, port} = await serve([], proxyHandler(target));
  try { assert.equal((await call(port, {method: 'POST', headers: {origin: `http://127.0.0.1:${port}`}})).text, target); }
  finally { gateway.close(); up.close(); }
});

test('static files stay inside the directory', async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'mui-serve-'));
  fs.writeFileSync(path.join(dir, 'index.html'), 'home');
  fs.writeFileSync(path.join(dir, 'a.wasm'), '0123456789');
  fs.writeFileSync(path.join(dir, '.env'), 'hidden');
  fs.writeFileSync(path.join(dir, 'k.key'), 'hidden');
  const {gateway, port} = await serve([], staticHandler(dir));
  try {
    assert.equal((await call(port)).text, 'home');
    assert.equal((await call(port, {path: '/a.wasm'})).headers['content-type'], 'application/wasm');
    const part = await call(port, {path: '/a.wasm', headers: {range: 'bytes=2-4'}});
    assert.deepEqual([part.status, part.text], [206, '234']);
    for (const bad of ['/.env', '/k.key', '/../x.txt', '/%2e%2e/x.txt', '/..%5cx.txt']) assert.equal((await call(port, {path: bad})).status, 404, bad);
  } finally { gateway.close(); fs.rmSync(dir, {recursive: true, force: true}); }
});
