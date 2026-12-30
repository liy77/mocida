#!/usr/bin/env node
// Development server for MocidaUI browser builds.
//   node mocida/tools/mui-serve.mjs [DIR] [options]
// Only this computer is served unless --allow or --tunnel opens access.
// Other development servers can reuse the same rules through createGateway.
import dns from 'node:dns/promises';
import http from 'node:http';
import net from 'node:net';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {spawn, spawnSync} from 'node:child_process';
import {createHash, randomBytes, randomInt, timingSafeEqual} from 'node:crypto';
import {fileURLToPath, pathToFileURL} from 'node:url';

export const ACCESS_HELP = `  --port N              port to listen on
  --allow LIST          who else may connect: none (default), lan, tailscale,
                        any, an IP address or a CIDR range such as 192.168.0.0/24
  --deny LIST           addresses or ranges refused even when allowed
  --allow-host LIST     extra host names accepted in the Host header
  --tunnel              open a temporary Cloudflare quick tunnel
  --tunnel-approve      approve each tunnel device from this computer
  --tunnel-email LIST   protect the tunnel with a Cloudflare email PIN
  --tunnel-open         open the tunnel without the access key
  --tunnel-link FILE    write the tunnel link to FILE instead of printing it
  -h, --help            show this help
LIST values are comma-separated, and each option may be repeated.`;

const GROUPS = {
  lan: ['10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16', '169.254.0.0/16'],
  tailscale: ['100.64.0.0/10'],
  any: ['0.0.0.0/0', '::/0'],
};
const ACCESS_PATH = '/__mui/access';
const ACCESS_COOKIE = 'mui_access';
const DEVICES_PATH = '/__mui/devices';

// ---------------------------------------------------------------- options
function addRange(list, text) {
  const [address, bits, rest] = text.split('/');
  const family = net.isIP(address);
  if (!family || rest !== undefined) throw Error(`invalid address or range: ${text}`);
  const type = family === 4 ? 'ipv4' : 'ipv6';
  if (bits === undefined) return list.addAddress(address, type);
  const max = family === 4 ? 32 : 128;
  if (!/^\d{1,3}$/.test(bits) || Number(bits) > max) throw Error(`invalid range: ${text}`);
  list.addSubnet(address, Number(bits), type);
}

function ranges(values) {
  const list = new net.BlockList();
  for (const v of values) for (const r of GROUPS[v] || [v]) addRange(list, r);
  return list;
}

/** Parses the access options. `extra` maps other options to true when they take a value. */
export function parseOptions(argv, {port = 8765, extra = {}} = {}) {
  const o = {port, allow: [], deny: [], hosts: [], tunnel: false, emails: [], open: false, approve: false, link: '', help: false, rest: [], extra: {}};
  const valued = {'--port': 1, '--allow': 1, '--deny': 1, '--allow-host': 1, '--tunnel-email': 1, '--tunnel-link': 1};
  const lists = {'--allow': 'allow', '--deny': 'deny', '--allow-host': 'hosts', '--tunnel-email': 'emails'};
  for (let i = 0; i < argv.length; i++) {
    let [flag, value] = argv[i].startsWith('--') && argv[i].includes('=')
      ? [argv[i].slice(0, argv[i].indexOf('=')), argv[i].slice(argv[i].indexOf('=') + 1)] : [argv[i], undefined];
    if (valued[flag] || extra[flag]) {
      if (value === undefined) value = argv[++i];
      if (!value || value.startsWith('--')) throw Error(`${flag} needs a value`);
    }
    if (flag === '-h' || flag === '--help') o.help = true;
    else if (flag === '--port') {
      o.port = Number(value);
      if (!Number.isInteger(o.port) || o.port < 1 || o.port > 65535) throw Error(`invalid port: ${value}`);
    } else if (lists[flag]) o[lists[flag]].push(...value.split(',').map((s) => s.trim().toLowerCase()).filter(Boolean));
    else if (flag === '--tunnel') o.tunnel = true;
    else if (flag === '--tunnel-open') o.open = o.tunnel = true;
    else if (flag === '--tunnel-approve') o.approve = o.tunnel = true;
    else if (flag === '--tunnel-link') o.link = path.resolve(value);
    else if (flag in extra) o.extra[flag] = extra[flag] ? value : true;
    else if (flag.startsWith('-')) throw Error(`unknown option: ${flag}`);
    else o.rest.push(flag);
  }
  if (o.allow.includes('none')) {
    if (o.allow.some((v) => v !== 'none')) throw Error('--allow none cannot be combined with other --allow values');
    o.allow = [];
  }
  ranges(o.allow);
  ranges(o.deny);
  for (const h of o.hosts) if (!/^[a-z0-9]([a-z0-9.-]*[a-z0-9])?$/.test(h)) throw Error(`invalid host name: ${h}`);
  for (const e of o.emails) if (!/^(\*|[^\s@,]+)@[a-z0-9.-]+\.[a-z]+$/.test(e)) throw Error(`invalid email: ${e}`);
  if (o.emails.length) o.tunnel = true;
  if (o.emails.length && o.open) throw Error('--tunnel-open cannot be combined with --tunnel-email');
  if (o.approve && (o.open || o.emails.length)) throw Error('--tunnel-approve cannot be combined with --tunnel-open or --tunnel-email');
  if (o.link && !o.tunnel) throw Error('--tunnel-link requires --tunnel');
  return o;
}

// ---------------------------------------------------------------- rules
const plain = (address = '') => address.replace(/^::ffff:(?=\d+\.)/, '');
const inList = (list, address) => {
  const family = net.isIP(address);
  return family !== 0 && list.check(address, family === 4 ? 'ipv4' : 'ipv6');
};
const loopback = ranges(['127.0.0.0/8', '::1']);
export const isLoopback = (address) => inList(loopback, plain(address));

/** Decides which peers may connect directly. This computer is always allowed. */
export function accessRules({allow = [], deny = []}) {
  const yes = ranges(allow), no = ranges(deny);
  return {
    shared: allow.length > 0,
    denied: (address) => inList(no, plain(address)),
    allows: (address) => isLoopback(address) || (!inList(no, plain(address)) && inList(yes, plain(address))),
  };
}

/** IPv4 addresses of this computer on other networks. */
export function networkAddresses() {
  return Object.values(os.networkInterfaces()).flat().filter((a) => a && a.family === 'IPv4' && !a.internal).map((a) => a.address);
}

// ---------------------------------------------------------------- tunnel
export function findCloudflared(env = process.env) {
  if (env.CLOUDFLARED) return env.CLOUDFLARED;
  const exe = process.platform === 'win32' ? 'cloudflared.exe' : 'cloudflared';
  const dirs = (env.PATH || env.Path || '').split(path.delimiter).filter(Boolean);
  if (process.platform === 'win32') {
    for (const base of [env.LOCALAPPDATA, env['ProgramFiles(x86)'], env.ProgramFiles, env.PROGRAMFILES]) if (base) dirs.push(path.join(base, 'cloudflared'));
  }
  for (const dir of dirs) {
    const file = path.join(dir.replaceAll('"', ''), exe);
    if (fs.existsSync(file)) return file;
  }
  return '';
}

/** The quick tunnel address announced in cloudflared output. */
export function tunnelAddress(text) {
  for (const m of text.matchAll(/https:\/\/([a-z0-9-]+)\.trycloudflare\.com/g)) if (m[1] !== 'api') return m[0];
  return '';
}

/** Starts a Cloudflare quick tunnel to a loopback port. */
export function openTunnel(port, {emails = [], command = findCloudflared(), timeout = 60000, onExit = () => {}} = {}) {
  if (!command) {
    return Promise.reject(Error('cloudflared was not found. Install it (winget install Cloudflare.cloudflared, brew install cloudflared) or set CLOUDFLARED to its path.'));
  }
  // An empty configuration keeps a named tunnel setup from overriding the quick tunnel.
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'mui-tunnel-'));
  const config = path.join(dir, 'config.yml');
  fs.writeFileSync(config, '{}\n');
  const args = ['tunnel', '--config', config, '--no-autoupdate', '--url', `http://127.0.0.1:${port}`];
  for (const e of emails) args.push('--allowed-mail', e);
  const child = spawn(command, args, {stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true});
  let stopped = false, ready = false, output = '';
  const stop = () => {
    if (stopped) return;
    stopped = true;
    process.off('exit', stop);
    if (child.exitCode === null && child.pid) {
      if (process.platform === 'win32') spawnSync('taskkill', ['/pid', String(child.pid), '/t', '/f'], {windowsHide: true});
      else child.kill('SIGTERM');
    }
    fs.rmSync(dir, {recursive: true, force: true});
  };
  process.on('exit', stop);
  return new Promise((resolve, reject) => {
    const fail = (why) => { clearTimeout(timer); stop(); reject(Error(`${why}\n${output.trim().split('\n').slice(-8).join('\n')}`)); };
    const timer = setTimeout(() => fail('cloudflared did not open a tunnel in time'), timeout);
    const take = (chunk) => {
      if (ready) return;
      output = (output + chunk).slice(-16000);
      const url = tunnelAddress(output);
      if (url && /Registered tunnel connection/i.test(output)) {
        ready = true;
        clearTimeout(timer);
        resolve({url, stop, published: () => tunnelPublished(url, {alive: () => !stopped})});
      }
    };
    child.stdout.on('data', take);
    child.stderr.on('data', take);
    child.on('error', (e) => { if (!ready) fail(`cannot start cloudflared: ${e.message}`); });
    child.on('exit', (code) => {
      if (stopped) return;
      if (!ready) return fail(`cloudflared exited with code ${code}`);
      stop();
      onExit(code);
    });
  });
}

/**
 * Resolves true once the authoritative servers publish a quick tunnel name.
 * Asking them directly keeps an early miss out of the local resolver's cache.
 */
export async function tunnelPublished(url, {limit = 30 * 60000, every = 10000, alive = () => true} = {}) {
  const name = new URL(url).hostname;
  const resolver = new dns.Resolver({timeout: 4000, tries: 1});
  try {
    const servers = await dns.resolveNs(name.split('.').slice(1).join('.'));
    resolver.setServers((await Promise.all(servers.map((s) => dns.resolve4(s).catch(() => [])))).flat());
  } catch { return true; }
  for (const end = Date.now() + limit; alive() && Date.now() < end;) {
    try { if ((await resolver.resolve4(name)).length) return true; } catch (e) {
      if (!['ENOTFOUND', 'ENODATA'].includes(e.code)) return true;
    }
    await new Promise((r) => setTimeout(r, every).unref());
  }
  return false;
}

// ---------------------------------------------------------------- gateway
const digest = (text) => createHash('sha256').update(String(text)).digest();
const same = (a, b) => timingSafeEqual(digest(a), digest(b));

function reply(res, status, text = '', headers = {}) {
  res.writeHead(status, {'content-type': 'text/plain; charset=utf-8', 'cache-control': 'no-store', 'x-content-type-options': 'nosniff', ...headers});
  res.end(text);
}

function accessPage(res, status, wrong) {
  reply(res, status, `<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Access key</title><style>body{margin:0;min-height:100vh;display:grid;place-items:center;background:#111;color:#eee;font:16px system-ui,sans-serif}
form{display:grid;gap:12px;width:min(340px,calc(100vw - 40px))}input,button{font:inherit;padding:10px;border:1px solid #555;background:#1c1c1c;color:inherit}button{background:#eee;color:#111;cursor:pointer}p{margin:0;color:#ff9d8a}</style>
<form method="post" action="${ACCESS_PATH}"><label for="key">Access key</label><input id="key" name="key" type="password" autocomplete="off" required autofocus>
${wrong ? '<p>Wrong access key.</p>' : ''}<button>Open</button></form></html>`,
  {'content-type': 'text/html; charset=utf-8', 'content-security-policy': "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'", 'referrer-policy': 'no-referrer'});
}

const escapeHtml = (text) => String(text).replace(/[&<>"']/g, (c) => `&#${c.charCodeAt(0)};`);
const WORDS = {
  en: {ask: 'Request access', askNote: 'The owner of this server approves each device.', wait: 'Waiting for approval',
    waitNote: 'Approve this code on the computer running the server. This page continues on its own.',
    full: 'Too many devices are waiting. Try again in a few minutes.', devices: 'Tunnel devices',
    devicesNote: 'Approve only a code you can see on your own device.', none: 'No devices yet. Open this link on the other device:',
    approve: 'Approve', deny: 'Deny', revoke: 'Remove', allowed: 'Allowed', refresh: 'Refresh'},
  pt: {ask: 'Pedir acesso', askNote: 'O dono deste servidor aprova cada aparelho.', wait: 'Aguardando aprovação',
    waitNote: 'Aprove este código no computador onde o servidor está rodando. Esta página continua sozinha.',
    full: 'Há muitos aparelhos esperando. Tente de novo em alguns minutos.', devices: 'Aparelhos do túnel',
    devicesNote: 'Aprove só um código que você esteja vendo no seu próprio aparelho.', none: 'Nenhum aparelho ainda. Abra este link no outro aparelho:',
    approve: 'Aprovar', deny: 'Recusar', revoke: 'Remover', allowed: 'Liberado', refresh: 'Atualizar'},
};
const wordsFor = (req) => (/^\s*pt/i.test(String(req.headers['accept-language'] || '')) ? ['pt-BR', WORDS.pt] : ['en', WORDS.en]);

function devicePage(res, status, lang, title, body, refresh = 0) {
  reply(res, status, `<!doctype html><html lang="${lang}"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">${refresh ? `<meta http-equiv="refresh" content="${refresh}">` : ''}
<title>${title}</title><style>*{box-sizing:border-box}body{margin:0;min-height:100vh;display:grid;place-items:center;background:#111;color:#eee;font:16px/1.5 system-ui,sans-serif}
main{display:grid;gap:14px;width:min(440px,calc(100vw - 40px));padding:24px 0}h1{margin:0;font-size:24px}p{margin:0;color:#bbb;overflow-wrap:anywhere}a{color:#eee}
.code{font:700 44px/1.1 ui-monospace,monospace;letter-spacing:.2em;color:#eee}section{display:grid;gap:10px;padding:16px;border:1px solid #444}section .code{font-size:28px}
.row{display:flex;gap:10px}form{flex:1}button{width:100%;min-height:48px;font:inherit;font-weight:600;border:1px solid #666;background:#eee;color:#111;cursor:pointer}button.quiet{background:#1c1c1c;color:#eee}</style>
<main><h1>${title}</h1>${body}</main></html>`,
  {'content-type': 'text/html; charset=utf-8', 'content-security-policy': "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'", 'referrer-policy': 'same-origin'});
}

/** A short, readable description of a browser. */
function deviceName(agent = '') {
  const system = /iPhone/.test(agent) ? 'iPhone' : /iPad/.test(agent) ? 'iPad' : /Android/.test(agent) ? 'Android'
    : /Windows/.test(agent) ? 'Windows' : /Mac OS/.test(agent) ? 'macOS' : /Linux/.test(agent) ? 'Linux' : '?';
  const browser = /Edg/.test(agent) ? 'Edge' : /Firefox|FxiOS/.test(agent) ? 'Firefox' : /SamsungBrowser/.test(agent) ? 'Samsung Internet'
    : /Chrome|CriOS/.test(agent) ? 'Chrome' : /Safari/.test(agent) ? 'Safari' : '?';
  return `${system} · ${browser}`;
}

/** Tunnel devices that wait until someone on this computer approves them. */
function deviceApprovals({log, panel}) {
  const devices = new Map();
  const WAIT = 10 * 60000, MOST = 5;
  const sweep = () => { for (const [id, d] of devices) if (!d.ok && Date.now() - d.at > WAIT) devices.delete(id); };
  const askForm = (w, note) => `<p>${note}</p><form method="post" action="${ACCESS_PATH}"><button>${w.ask}</button></form>`;
  return {
    async admit(req, res, address, token) {
      sweep();
      const [lang, w] = wordsFor(req);
      const mine = [...devices.values()].find((d) => token && same(d.token, token));
      const url = new URL(req.url, 'http://gateway');
      const asking = url.pathname === ACCESS_PATH;
      if (mine?.ok) {
        if (!asking) return true;
        reply(res, 303, '', {location: '/'});
        return false;
      }
      if (!['GET', 'HEAD'].includes(req.method) && !(asking && req.method === 'POST')) { reply(res, 401, 'approval required'); return false; }
      if (mine) {
        devicePage(res, 401, lang, w.wait, `<div class="code">${mine.code}</div><p>${w.waitNote}</p>`, 2);
        return false;
      }
      if (!asking || req.method !== 'POST') { devicePage(res, 401, lang, w.ask, askForm(w, w.askNote)); return false; }
      if (req.headers.origin && req.headers.origin !== `https://${String(req.headers.host).toLowerCase()}`) { reply(res, 403, 'cross-origin request refused'); return false; }
      const waiting = [...devices.values()].filter((d) => !d.ok);
      if (waiting.length >= MOST || waiting.filter((d) => d.address === address).length >= 2) {
        devicePage(res, 429, lang, w.ask, askForm(w, w.full));
        return false;
      }
      let code;
      do code = String(randomInt(1000, 10000)); while (waiting.some((d) => d.code === code));
      const d = {id: randomBytes(8).toString('hex'), token: randomBytes(24).toString('base64url'), code, address, name: deviceName(req.headers['user-agent']), at: Date.now(), ok: false};
      devices.set(d.id, d);
      log(`device ${d.code} (${d.name}, ${address || '?'}) asks for access: approve it at ${panel()}`);
      reply(res, 303, '', {location: ACCESS_PATH, 'set-cookie': `${ACCESS_COOKIE}=${d.token}; Path=/; Max-Age=86400; HttpOnly; Secure; SameSite=Lax`});
      return false;
    },
    async manage(req, res, origin, link) {
      sweep();
      const [lang, w] = wordsFor(req);
      if (req.method === 'POST') {
        if (req.headers.origin !== origin) return reply(res, 403, 'cross-origin request refused');
        const form = await readForm(req);
        const d = devices.get(form.get('id'));
        if (d && form.get('do') === 'approve') { d.ok = true; log(`device ${d.code} approved`); }
        else if (d) { devices.delete(d.id); log(`device ${d.code} removed`); }
        return reply(res, 303, '', {location: DEVICES_PATH});
      }
      if (req.method !== 'GET') return reply(res, 405, 'method not allowed');
      const button = (d, act, label, quiet) => `<form method="post" action="${DEVICES_PATH}"><input type="hidden" name="id" value="${d.id}"><input type="hidden" name="do" value="${act}"><button${quiet ? ' class="quiet"' : ''}>${label}</button></form>`;
      const list = [...devices.values()].sort((a, b) => a.ok - b.ok);
      const rows = list.map((d) => `<section><div class="code">${d.code}</div><p>${escapeHtml(d.name)} · ${escapeHtml(d.address || '?')}${d.ok ? ` · ${w.allowed}` : ''}</p>
<div class="row">${d.ok ? button(d, 'deny', w.revoke, true) : button(d, 'approve', w.approve) + button(d, 'deny', w.deny, true)}</div></section>`).join('');
      const body = `<p>${w.devicesNote}</p>${rows || `<p>${w.none} <a href="${escapeHtml(link)}">${escapeHtml(link)}</a></p>`}<p><a href="${DEVICES_PATH}">${w.refresh}</a></p>`;
      // Refreshing stops while a decision is pending, so a click is not lost.
      devicePage(res, 200, lang, w.devices, body, list.some((d) => !d.ok) ? 0 : 3);
    },
  };
}

function readForm(req) {
  return new Promise((resolve) => {
    let body = '';
    req.setEncoding('utf8');
    req.on('data', (d) => { body += d; if (body.length > 2048) { req.destroy(); resolve(new URLSearchParams()); } });
    req.on('end', () => resolve(new URLSearchParams(body)));
    req.on('error', () => resolve(new URLSearchParams()));
  });
}

const listen = (server, port, host) => new Promise((resolve, reject) => {
  server.once('error', reject);
  server.listen(port, host, () => { server.off('error', reject); resolve(server.address().port); });
});

/**
 * Serves `handler(req, res, client)` under the access options.
 * `client` is {origin, host, address, via: 'local' | 'network' | 'tunnel'}.
 */
export function createGateway(options, handler, {log = console.log, tunnel = openTunnel} = {}) {
  const rules = accessRules(options);
  const key = options.tunnel && !options.open && !options.approve && !options.emails.length ? randomBytes(18).toString('base64url') : '';
  const panel = () => `http://127.0.0.1:${port}${DEVICES_PATH}`;
  const approvals = options.approve ? deviceApprovals({log, panel}) : null;
  const session = randomBytes(24).toString('base64url');
  const failures = new Map();
  const machine = os.hostname().toLowerCase();
  let port = options.port, remote = null, tunnelOrigin = '';

  const run = (req, res, client) => {
    // A page on another site must not drive this server. "null" comes from
    // forms under a no-referrer policy, so the application decides about it.
    const from = req.headers.origin;
    if (from && from !== 'null' && from !== client.origin && !['GET', 'HEAD', 'OPTIONS'].includes(req.method)) return reply(res, 403, 'cross-origin request refused');
    Promise.resolve().then(() => handler(req, res, client)).catch((e) => {
      log(`request failed: ${e.message}`);
      if (!res.headersSent) reply(res, 500, 'internal error'); else res.destroy();
    });
  };

  const direct = http.createServer((req, res) => {
    const address = plain(req.socket.remoteAddress);
    if (!rules.allows(address)) return reply(res, 403, 'this network is not allowed');
    const local = isLoopback(address);
    // Proxies and outside tunnels arrive over loopback and would skip every rule.
    if (local && (req.headers['cf-connecting-ip'] || req.headers['x-forwarded-for'])) return reply(res, 403, 'forwarded requests are refused; use --tunnel');
    const host = String(req.headers.host || '').toLowerCase();
    const names = local ? ['127.0.0.1', 'localhost'] : [plain(req.socket.localAddress), machine, `${machine}.local`];
    const known = [...names, ...options.hosts].some((n) => host === `${n}:${port}` || (port === 80 && host === n));
    if (!known) return reply(res, 421, 'unknown host');
    if (approvals && req.url.split('?')[0] === DEVICES_PATH) {
      if (!local) return reply(res, 403, 'devices are approved on the server computer');
      approvals.manage(req, res, `http://${host}`, tunnelOrigin).catch(() => res.destroy());
      return;
    }
    run(req, res, {origin: `http://${host}`, host, address, via: local ? 'local' : 'network'});
  });
  direct.on('connection', (socket) => { if (!rules.allows(socket.remoteAddress || '')) socket.destroy(); });

  async function admitted(req, res, address) {
    if (!key && !approvals) return true;
    const cookies = String(req.headers.cookie || '').split(';').map((c) => c.trim()).filter(Boolean);
    const mine = cookies.find((c) => c.startsWith(`${ACCESS_COOKIE}=`));
    const others = cookies.filter((c) => c !== mine).join('; ');
    if (others) req.headers.cookie = others; else delete req.headers.cookie;
    const header = req.headers['x-mui-access'];
    delete req.headers['x-mui-access'];
    if (approvals) return approvals.admit(req, res, address, mine ? mine.slice(ACCESS_COOKIE.length + 1) : '');

    const url = new URL(req.url, 'http://gateway');
    const asking = url.pathname === ACCESS_PATH;
    if (!asking && mine && same(mine.slice(ACCESS_COOKIE.length + 1), session)) return true;

    const now = Date.now();
    const seen = failures.get(address);
    const recent = seen && now - seen.at < 60000 ? seen : {at: now, n: 0};
    if (recent.n >= 10) { reply(res, 429, 'too many attempts', {'retry-after': '60'}); return false; }
    const refuse = () => {
      if (failures.size > 1000) failures.clear();
      recent.n++;
      failures.set(address, recent);
    };
    if (!asking && header !== undefined) {
      if (same(header, key)) return true;
      refuse();
      reply(res, 401, 'wrong access key');
      return false;
    }
    if (!asking) { accessPage(res, 401, false); return false; }
    const given = (req.method === 'POST' ? await readForm(req) : url.searchParams).get('key') || '';
    if (!same(given.trim(), key)) { refuse(); accessPage(res, 401, given !== ''); return false; }
    reply(res, 303, '', {location: '/', 'referrer-policy': 'no-referrer', 'set-cookie': `${ACCESS_COOKIE}=${session}; Path=/; HttpOnly; Secure; SameSite=Lax`});
    return false;
  }

  // The tunnel has its own listener, so its visitors are never taken for this computer.
  const front = http.createServer(async (req, res) => {
    const host = String(req.headers.host || '').toLowerCase();
    if (!tunnelOrigin) return reply(res, 503, 'tunnel is starting');
    if (`https://${host}` !== tunnelOrigin) return reply(res, 421, 'unknown host');
    const address = plain(String(req.headers['cf-connecting-ip'] || ''));
    if (rules.denied(address)) return reply(res, 403, 'this network is not allowed');
    try {
      if (await admitted(req, res, address)) run(req, res, {origin: tunnelOrigin, host, address, via: 'tunnel'});
    } catch { if (!res.headersSent) reply(res, 400, 'bad request'); }
  });

  const close = () => {
    remote?.stop();
    remote = null;
    tunnelOrigin = '';
    if (options.link) fs.rmSync(options.link, {force: true});
    for (const s of [direct, front]) { s.close(); s.closeAllConnections(); }
  };

  return {
    close,
    async start() {
      port = await listen(direct, port, rules.shared ? '0.0.0.0' : '127.0.0.1');
      const urls = {local: `http://127.0.0.1:${port}`, network: [], tunnel: ''};
      log(`local:   ${urls.local}`);
      if (rules.shared) {
        urls.network = networkAddresses().map((a) => `http://${a}:${port}`);
        for (const u of urls.network) log(`network: ${u}`);
        log(`allowed: ${options.allow.join(', ')}`);
      }
      if (options.tunnel) {
        try {
          const inner = await listen(front, 0, '127.0.0.1');
          log('opening Cloudflare tunnel...');
          remote = await tunnel(inner, {emails: options.emails, onExit: (code) => {
            remote = null;
            tunnelOrigin = '';
            if (options.link) fs.rmSync(options.link, {force: true});
            log(`tunnel closed (cloudflared exited with code ${code})`);
          }});
        } catch (e) { close(); throw e; }
        tunnelOrigin = remote.url;
        urls.tunnel = key ? `${remote.url}${ACCESS_PATH}?key=${key}` : remote.url;
        if (options.link) {
          fs.writeFileSync(options.link, urls.tunnel + '\n', {mode: 0o600});
          log(`tunnel:  ${remote.url} (link in ${options.link})`);
        } else log(`tunnel:  ${urls.tunnel}`);
        log(key ? 'tunnel access needs the key in that link' : approvals ? `approve tunnel devices at ${panel()}`
          : options.emails.length ? `tunnel access limited to ${options.emails.join(', ')}` : 'warning: the tunnel is open to anyone with the link');
        if (options.emails.length) log('warning: Cloudflare email sessions may expire after a few seconds (cloudflared issue 1752); --tunnel-approve avoids that');
        const opened = remote;
        if (opened.published) {
          const slow = setTimeout(() => log('Cloudflare is still publishing the tunnel address; this can take several minutes, so keep this server running'), 5000);
          slow.unref();
          opened.published().then((ok) => {
            clearTimeout(slow);
            if (remote === opened) log(ok ? 'tunnel address is reachable' : 'the tunnel address is still not published');
          });
        }
      }
      return urls;
    },
  };
}

/** Request headers for a loopback upstream that only knows its own origin. */
export function upstreamHeaders(req, client, target) {
  const headers = {...req.headers, host: new URL(target).host, connection: 'close'};
  // Browsers hide the origin under a no-referrer policy but still vouch for the site.
  if (headers.origin === client.origin || (headers.origin === 'null' && headers['sec-fetch-site'] === 'same-origin')) headers.origin = target;
  for (const h of ['cf-connecting-ip', 'x-forwarded-for', 'x-forwarded-host', 'x-forwarded-proto', 'forwarded']) delete headers[h];
  return headers;
}

/** Marks upstream cookies Secure when the visitor came over HTTPS. */
export function downstreamHeaders(headers, client) {
  if (!client.origin.startsWith('https:') || !headers['set-cookie']) return headers;
  return {...headers, 'set-cookie': [].concat(headers['set-cookie']).map((c) => (/;\s*secure\s*(;|$)/i.test(c) ? c : `${c}; Secure`))};
}

// ---------------------------------------------------------------- handlers
export function proxyHandler(target) {
  const url = new URL(target);
  if (url.protocol !== 'http:' || !(url.hostname === 'localhost' || isLoopback(url.hostname.replace(/^\[|\]$/g, '')))) {
    throw Error('--upstream must be an http address on this computer, such as http://127.0.0.1:3000');
  }
  return (req, res, client) => {
    const up = http.request({host: url.hostname.replace(/^\[|\]$/g, ''), port: url.port || 80, method: req.method, path: req.url, headers: upstreamHeaders(req, client, url.origin), agent: false}, (r) => {
      res.writeHead(r.statusCode, downstreamHeaders(r.headers, client));
      r.pipe(res);
    });
    up.on('error', () => { if (!res.headersSent) reply(res, 502, 'upstream unavailable'); else res.destroy(); });
    res.on('close', () => up.destroy());
    req.pipe(up);
  };
}

const TYPES = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8', '.wasm': 'application/wasm', '.json': 'application/json; charset=utf-8',
  '.webmanifest': 'application/manifest+json', '.mui': 'text/plain; charset=utf-8', '.txt': 'text/plain; charset=utf-8',
  '.md': 'text/plain; charset=utf-8', '.wgsl': 'text/plain; charset=utf-8', '.hlsl': 'text/plain; charset=utf-8',
  '.glsl': 'text/plain; charset=utf-8', '.obj': 'text/plain; charset=utf-8', '.mtl': 'text/plain; charset=utf-8',
  '.png': 'image/png', '.jpg': 'image/jpeg', '.jpeg': 'image/jpeg', '.gif': 'image/gif', '.webp': 'image/webp',
  '.avif': 'image/avif', '.svg': 'image/svg+xml', '.ico': 'image/x-icon', '.ttf': 'font/ttf', '.otf': 'font/otf',
  '.woff': 'font/woff', '.woff2': 'font/woff2', '.glb': 'model/gltf-binary', '.gltf': 'model/gltf+json',
  '.bin': 'application/octet-stream', '.mp4': 'video/mp4', '.webm': 'video/webm', '.mp3': 'audio/mpeg',
  '.ogg': 'audio/ogg', '.wav': 'audio/wav',
};

export function staticHandler(directory) {
  const root = fs.realpathSync(directory);
  return (req, res) => {
    if (req.method !== 'GET' && req.method !== 'HEAD') return reply(res, 405, 'method not allowed', {allow: 'GET, HEAD'});
    let name;
    try { name = decodeURIComponent(req.url.split('?')[0]); } catch { return reply(res, 400, 'bad path'); }
    const parts = name.split('/').filter(Boolean);
    if (!name.startsWith('/') || parts.some((p) => p.startsWith('.') || /[\\:\0]/.test(p))) return reply(res, 404, 'not found');
    let file, stat;
    try {
      file = path.join(root, ...parts);
      if (fs.statSync(file).isDirectory()) file = path.join(file, 'index.html');
      file = fs.realpathSync(file);
      stat = fs.statSync(file);
    } catch { return reply(res, 404, 'not found'); }
    const type = TYPES[path.extname(file).toLowerCase()];
    if (!file.startsWith(root + path.sep) || !stat.isFile() || !type) return reply(res, 404, 'not found');
    const headers = {'content-type': type, 'cache-control': 'no-cache', 'accept-ranges': 'bytes', 'x-content-type-options': 'nosniff'};
    let start = 0, end = stat.size - 1, status = 200;
    const range = /^bytes=(\d*)-(\d*)$/.exec(req.headers.range || '');
    if (range && (range[1] || range[2])) {
      if (range[1]) { start = Number(range[1]); if (range[2]) end = Math.min(end, Number(range[2])); }
      else start = Math.max(0, stat.size - Number(range[2]));
      if (start > end) return reply(res, 416, '', {'content-range': `bytes */${stat.size}`});
      status = 206;
      headers['content-range'] = `bytes ${start}-${end}/${stat.size}`;
    }
    res.writeHead(status, {...headers, 'content-length': end - start + 1});
    if (req.method === 'HEAD' || stat.size === 0) return res.end();
    fs.createReadStream(file, {start, end}).on('error', () => res.destroy()).pipe(res);
  };
}

// ---------------------------------------------------------------- command line
async function main(argv) {
  const usage = `usage: node mocida/tools/mui-serve.mjs [DIR] [options]\nServes a MocidaUI browser build (default build/mui-web/dist, port 8765).\n\n  --upstream URL        forward to a local server instead of serving DIR\n${ACCESS_HELP}`;
  let options, handler;
  try {
    options = parseOptions(argv, {extra: {'--upstream': true}});
    if (options.help) return console.log(usage);
    if (options.rest.length > 1 || (options.rest.length && options.extra['--upstream'])) throw Error('give either DIR or --upstream');
    if (options.extra['--upstream']) handler = proxyHandler(options.extra['--upstream']);
    else {
      const dir = options.rest[0] || path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../build/mui-web/dist');
      if (!fs.existsSync(path.join(dir, 'index.html'))) throw Error(`${dir} has no index.html; build it with python build.py mui-web`);
      handler = staticHandler(dir);
    }
  } catch (e) {
    console.error(`mui-serve: ${e.message}\n\n${usage}`);
    process.exitCode = 2;
    return;
  }
  const gateway = createGateway(options, handler, {log: (m) => console.log(`[mui-serve] ${m}`)});
  for (const signal of ['SIGINT', 'SIGTERM', 'SIGHUP']) process.on(signal, () => { gateway.close(); process.exit(0); });
  try { await gateway.start(); } catch (e) { console.error(`mui-serve: ${e.message}`); process.exit(1); }
}

const invoked = (() => { try { return pathToFileURL(fs.realpathSync(process.argv[1])).href; } catch { return ''; } })();
if (invoked === import.meta.url) await main(process.argv.slice(2));
